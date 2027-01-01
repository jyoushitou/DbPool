/// @file        source/source/DbPool.cpp
/// @brief       通用数据库连接池生命周期、连接管理与监控实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "DbPool.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "Utils.h"

namespace Sql
{
    /// @brief 首次调用时构造连接池单例（C++11 局部静态初始化线程安全）
    DbPool& DbPool::Instance()
    {
        static DbPool instance;
        return instance;
    }

    /// @brief 校验配置并预创建连接，成功后保存连接池配置、后端配置副本和创建函数，并启动监控线程
    DbPoolResult DbPool::initImpl(const DbPoolConfig& poolConfig, std::any connectionConfig,
                                  ConnectionCreator creator)
    {
        // 模板 init 一定会传入连接创建函数，这里防御空函数调用
        if (!creator)
        {
            Utils::Out::Release::outErr("连接池初始化失败：连接创建函数为空");
            return DbPoolResult::InvalidParam;
        }

        if (poolConfig.initSize < 0 || poolConfig.maxSize <= 0 ||
            poolConfig.initSize > poolConfig.maxSize || poolConfig.idleTimeoutSeconds < 0)
        {
            Utils::Out::Release::outErr("连接池配置非法：initSize/maxSize/idleTimeoutSeconds");
            return DbPoolResult::InvalidParam;
        }
        if (poolConfig.backup.enabled && poolConfig.backup.intervalSeconds == 0)
        {
            Utils::Out::Release::outErr("连接池配置非法：备份间隔必须大于 0");
            return DbPoolResult::InvalidParam;
        }
        if (poolConfig.cache.enabled &&
            (poolConfig.cache.hotWindowSeconds == 0 || poolConfig.cache.hotTableCount == 0 ||
             poolConfig.cache.maxCachedRows == 0 || poolConfig.cache.cacheTtlSeconds == 0))
        {
            Utils::Out::Release::outErr(
                "连接池配置非法：缓存时间窗、热点表数量、缓存行数和缓存过期时间必须大于 0");
            return DbPoolResult::InvalidParam;
        }

        // shutdown 会 join 监控线程；线程仍可 join 说明连接池正在使用中
        if (monitorThread_.joinable())
        {
            Utils::Out::Release::outErr("连接池已经初始化，请先调用 shutdown()");
            return DbPoolResult::AlreadyInitialized;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            // 清理调用方已释放但尚未归还的失效借出记录，避免阻止重新初始化
            PurgeExpiredConnectionsLocked();
            if (!idleQueue_.empty() || !leasedConnections_.empty())
            {
                Utils::Out::Release::outErr("连接池仍有连接未释放，无法重新初始化");
                return DbPoolResult::AlreadyInitialized;
            }
        }

        // 先在锁外创建全部常驻连接，避免连接耗时操作阻塞其他线程
        std::vector<std::shared_ptr<Connection>> created;
        created.reserve(static_cast<size_t>(poolConfig.initSize));
        for (int i = 0; i < poolConfig.initSize; ++i)
        {
            std::shared_ptr<Connection> conn = creator(false, connectionConfig);
            if (!conn)
            {
                // 单条预创建连接失败时重试一次
                Utils::Out::Release::outErr("创建连接失败，准备重试一次");
                conn = creator(false, connectionConfig);
            }

            if (!conn)
            {
                Utils::Out::Release::outErr("连接池初始化失败");
                return DbPoolResult::Failed;
            }

            conn->ownerPool_ = this;
            created.push_back(std::move(conn));
        }

        // 全部创建成功后再一次性切换连接池状态
        {
            std::lock_guard<std::mutex> lock(mutex_);
            connectionCreator_ = std::move(creator);
            connectionConfig_ = std::move(connectionConfig);
            poolConfig_ = poolConfig;
            ConfigureCacheState(poolConfig.cache);
            for (std::shared_ptr<Connection>& conn : created)
            {
                idleQueue_.push(std::move(conn));
            }
            stop_.store(false);
            shuttingDown_ = false;
        }

        monitorThread_ = std::thread(&DbPool::MonitorLoop, this);
        Utils::Out::Release::outMsg("连接池初始化完成，预创建连接数：" + std::to_string(poolConfig.initSize));
        return DbPoolResult::Success;
    }

    /// @brief 取出空闲连接或创建临时连接，并将连接登记为 weak_ptr 借出记录
    std::shared_ptr<Connection> DbPool::GetConnection()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!connectionCreator_)
        {
            return nullptr;
        }
        // 释放已过期连接的计数名额
        PurgeExpiredConnectionsLocked();

        if (!idleQueue_.empty())
        {
            // 空闲队列强持有的 shared_ptr 移交给调用方，池内改为 weak_ptr 跟踪
            std::shared_ptr<Connection> conn = std::move(idleQueue_.front());
            idleQueue_.pop();
            leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
            return conn;
        }

        // 没有空闲连接且未达到上限时，按初始化时绑定的类型和配置创建临时连接
        if (connectionCreator_ &&
            idleQueue_.size() + leasedConnections_.size() < static_cast<size_t>(poolConfig_.maxSize))
        {
            std::shared_ptr<Connection> conn = connectionCreator_(true, connectionConfig_);
            if (conn)
            {
                conn->ownerPool_ = this;
                leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
                return conn;
            }
        }

        return nullptr;
    }

    /// @brief 移除弱引用已失效的借出记录（调用方必须持有 mutex_）
    void DbPool::PurgeExpiredConnectionsLocked()
    {
        for (auto it = leasedConnections_.begin(); it != leasedConnections_.end();)
        {
            if (it->second.expired())
            {
                it = leasedConnections_.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    /// @brief 收集待关闭连接并清空空闲、借出容器（调用方必须持有 mutex_）
    std::vector<std::shared_ptr<Connection>> DbPool::TakeConnectionsLocked(bool& hadBorrowed)
    {
        hadBorrowed = false;
        PurgeExpiredConnectionsLocked();

        std::vector<std::shared_ptr<Connection>> closing;
        closing.reserve(idleQueue_.size() + leasedConnections_.size());
        while (!idleQueue_.empty())
        {
            if (idleQueue_.front())
            {
                closing.push_back(std::move(idleQueue_.front()));
            }
            idleQueue_.pop();
        }

        for (auto& entry : leasedConnections_)
        {
            if (std::shared_ptr<Connection> conn = entry.second.lock())
            {
                closing.push_back(std::move(conn));
                hadBorrowed = true;
            }
        }
        leasedConnections_.clear();
        return closing;
    }

    /// @brief 校验借出记录、检查连接可用性，并归还到空闲队列或交给等待者
    DbPoolResult DbPool::ReConnection(std::shared_ptr<Connection> conn)
    {
        if (!conn)
        {
            Utils::Out::Release::outErr("归还了空连接");
            return DbPoolResult::InvalidParam;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!connectionCreator_)
            {
                Utils::Out::Release::outErr("连接池未初始化或已关闭，无法归还连接");
                return DbPoolResult::NotInitialized;
            }
            if (leasedConnections_.find(conn.get()) == leasedConnections_.end())
            {
                Utils::Out::Release::outErr("归还了不属于当前借出记录的连接");
                return DbPoolResult::NotLeased;
            }
        }

        DbPoolResult result = DbPoolResult::Success;
        // Ping 在锁外执行，避免网络/驱动检查阻塞连接池其他操作
        if (!conn->Ping())
        {
            Utils::Out::Release::outMsg("归还的连接不可用，准备销毁并重建");
            const bool tempConnect = conn->GetTempConnect();

            // 移除旧连接记录并用同一套类型和配置重建替代连接
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!connectionCreator_)
                {
                    Utils::Out::Release::outErr("连接池已关闭，无法重建借出连接");
                    return DbPoolResult::NotInitialized;
                }
                leasedConnections_.erase(conn.get());
                conn.reset();

                std::shared_ptr<Connection> replacement = connectionCreator_(tempConnect, connectionConfig_);
                if (!replacement)
                {
                    Utils::Out::Release::outErr("归还的连接重连失败");
                    return DbPoolResult::Failed;
                }
                replacement->ownerPool_ = this;
                leasedConnections_.insert_or_assign(replacement.get(), std::weak_ptr<Connection>(replacement));
                conn = std::move(replacement);
                result = DbPoolResult::Rebuilt;
            }
        }

        // 在锁内决定是交接给等待者还是放回空闲队列
        WaitCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!connectionCreator_)
            {
                Utils::Out::Release::outErr("连接池已关闭，无法完成连接归还");
                return DbPoolResult::NotInitialized;
            }
            const auto it = leasedConnections_.find(conn.get());
            if (it == leasedConnections_.end())
            {
                Utils::Out::Release::outErr("归还连接时借出记录已失效");
                return DbPoolResult::NotLeased;
            }
            if (!waitQueue_.empty())
            {
                cb = std::move(waitQueue_.front());
                waitQueue_.pop();
            }
            else
            {
                // 空闲计时从归还池的这一刻开始，监控线程据此计算空闲超时
                conn->SetUpdateLastTime();
                leasedConnections_.erase(it);
                idleQueue_.push(std::move(conn));
                return result;
            }
        }

        if (cb)
        {
            cb(std::move(conn)); // 借出记录转移给等待回调，回调返回后由回调负责归还
        }
        return result;
    }

    /// @brief 有空闲连接时立即交付，否则将回调放入等待队列
    DbPoolResult DbPool::WaitForConnection(WaitCallback cb)
    {
        if (!cb)
        {
            return DbPoolResult::InvalidParam;
        }

        std::shared_ptr<Connection> conn;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!connectionCreator_)
            {
                return DbPoolResult::NotInitialized;
            }
            // 清理因调用方放弃借出连接而产生的失效记录
            PurgeExpiredConnectionsLocked();

            if (!idleQueue_.empty())
            {
                conn = std::move(idleQueue_.front());
                idleQueue_.pop();
                leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
            }
            else
            {
                if (waitQueue_.size() >= poolConfig_.waitQueueMax)
                {
                    Utils::Out::Release::outMsg("等待队列已满，拒绝等待");
                    return DbPoolResult::WaitQueueFull;
                }

                // 当前无空闲连接，仅排队回调，等待后续 ReConnection 唤醒
                waitQueue_.push(std::move(cb));
                return DbPoolResult::Success;
            }
        }

        // 回调在锁外执行，由回调负责最终归还这个 shared_ptr
        cb(std::move(conn));
        return DbPoolResult::Success;
    }

    /// @brief 读取当前等待队列长度
    size_t DbPool::WaitQueueSize()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return waitQueue_.size();
    }

    /// @brief 设置停止标志并唤醒监控线程，不等待其退出
    void DbPool::StopMonitor()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_.store(true);
        }
        monitorCv_.notify_all();
    }

    /// @brief 停止监控并关闭全部连接；关闭时仍被借出的连接也会被强制关闭并失效
    DbPoolResult DbPool::shutdown()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            shuttingDown_ = true;
        }
        StopBackup();
        StopMonitor();
        if (monitorThread_.joinable())
        {
            monitorThread_.join();
        }

        std::vector<std::shared_ptr<Connection>> closing;
        bool hadBorrowed = false;
        {
            // 监控线程已退出；在锁内收集空闲与借出连接，清空容器并停止后续借出
            std::lock_guard<std::mutex> lock(mutex_);
            closing = TakeConnectionsLocked(hadBorrowed);
            while (!waitQueue_.empty())
            {
                waitQueue_.pop();
            }
            connectionCreator_ = nullptr;
            shuttingDown_ = false;
        }

        // 在锁外关闭底层数据库句柄；借出连接对象由调用方持有的 shared_ptr 维持生命周期
        for (const std::shared_ptr<Connection>& conn : closing)
        {
            if (conn)
            {
                conn->ownerPool_ = nullptr;
                conn->Close();
            }
        }
        ClearCache();

        if (hadBorrowed)
        {
            Utils::Out::Release::outErr("关闭连接池时仍有借出连接未归还，相关连接已强制关闭并失效");
            return DbPoolResult::ClosedWithBorrowed;
        }

        Utils::Out::Release::outMsg("连接池已关闭");
        return DbPoolResult::Success;
    }

    /// @brief 周期巡检空闲队列并回收超时临时连接，同时清理失效借出记录
    void DbPool::MonitorLoop()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stop_.load())
        {
            // 巡检间隔为超时时间的 1/3，并限制在 5~60 秒之间
            const int interval = std::max(5, std::min(60, poolConfig_.idleTimeoutSeconds / 3));
            monitorCv_.wait_for(lock, std::chrono::seconds(interval), [this]() { return stop_.load(); });

            if (stop_.load())
            {
                break;
            }

            // 本轮只检查进入循环时已有的空闲连接，避免持续有连接归还导致循环不结束
            const size_t count = idleQueue_.size();
            for (size_t i = 0; i < count; ++i)
            {
                std::shared_ptr<Connection> conn = std::move(idleQueue_.front());
                idleQueue_.pop();

                // 临时连接空闲超时：离开作用域时释放 shared_ptr，由连接析构函数关闭底层句柄
                if (conn->GetTempConnect() && poolConfig_.idleTimeoutSeconds < conn->GetIdleSeconds())
                {
                    continue;
                }

                idleQueue_.push(std::move(conn));
            }
            PurgeExpiredConnectionsLocked();
        }
    }

} // namespace Sql
