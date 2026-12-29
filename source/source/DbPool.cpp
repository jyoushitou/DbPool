/// @file        source/source/DbPool.cpp
/// @brief       通用数据库连接池实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "DbPool.h"

#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Utils.h"

namespace Sql
{
    DbPool& DbPool::Instance()
    {
        static DbPool instance;
        return instance;
    }

    DbPool::~DbPool()
    {
        StopMonitor();
        if (monitorThread_.joinable())
        {
            monitorThread_.join();
        }
        std::vector<std::shared_ptr<Connection>> closing;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closing.reserve(idleQueue_.size() + leasedConnections_.size());
            while (!idleQueue_.empty())
            {
                if (idleQueue_.front())
                {
                    closing.push_back(idleQueue_.front());
                }
                idleQueue_.pop();
            }
            for (auto& entry : leasedConnections_)
            {
                if (std::shared_ptr<Connection> conn = entry.second.lock())
                {
                    closing.push_back(std::move(conn));
                }
            }
            leasedConnections_.clear();
            while (!waitQueue_.empty())
            {
                waitQueue_.pop();
            }
        }

        for (const std::shared_ptr<Connection>& conn : closing)
        {
            conn->Close();
        }
    }

    bool DbPool::init(const DbPoolConfig& config, Factory factory)
    {
        if (!factory)
        {
            Utils::Out::Release::outErr("连接池初始化失败：连接工厂为空");
            return false;
        }

        if (config.initSize < 0 || config.maxSize <= 0 || config.initSize > config.maxSize ||
            config.idleTimeoutSeconds < 0)
        {
            Utils::Out::Release::outErr("连接池配置非法：initSize/maxSize/idleTimeoutSeconds");
            return false;
        }

        if (monitorThread_.joinable())
        {
            Utils::Out::Release::outErr("连接池已经初始化，请先调用 shutdown()");
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            PurgeExpiredConnectionsLocked();
            if (!idleQueue_.empty() || !leasedConnections_.empty())
            {
                Utils::Out::Release::outErr("连接池仍有连接未释放，无法重新初始化");
                return false;
            }
        }

        std::vector<std::shared_ptr<Connection>> created;
        created.reserve(static_cast<size_t>(config.initSize));
        for (int i = 0; i < config.initSize; ++i)
        {
            std::shared_ptr<Connection> conn(factory(false));
            if (!conn)
            {
                Utils::Out::Release::outErr("创建连接失败，准备重试一次");
                conn.reset(factory(false));
            }

            if (!conn)
            {
                Utils::Out::Release::outErr("连接池初始化失败");
                return false;
            }

            created.push_back(std::move(conn));
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            factory_ = std::move(factory);
            config_ = config;
            for (std::shared_ptr<Connection>& conn : created)
            {
                idleQueue_.push(std::move(conn));
            }
            stop_.store(false);
        }

        monitorThread_ = std::thread(&DbPool::MonitorLoop, this);
        Utils::Out::Release::outMsg("连接池初始化完成，预创建连接数：" + std::to_string(config.initSize));
        return true;
    }

    std::shared_ptr<Connection> DbPool::GetConnection()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        PurgeExpiredConnectionsLocked();

        if (!idleQueue_.empty())
        {
            std::shared_ptr<Connection> conn = std::move(idleQueue_.front());
            idleQueue_.pop();
            leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
            return conn;
        }

        if (factory_ && idleQueue_.size() + leasedConnections_.size() < static_cast<size_t>(config_.maxSize))
        {
            std::shared_ptr<Connection> conn(factory_(true));
            if (conn)
            {
                leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
                return conn;
            }
        }

        return nullptr;
    }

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

    void DbPool::ReConnection(std::shared_ptr<Connection> conn)
    {
        if (!conn)
        {
            Utils::Out::Release::outErr("归还了空连接");
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (leasedConnections_.find(conn.get()) == leasedConnections_.end())
            {
                Utils::Out::Release::outErr("归还了不属于当前借出记录的连接");
                return;
            }
        }

        if (!conn->Ping())
        {
            Utils::Out::Release::outMsg("归还的连接不可用，准备销毁并重建");
            const bool tempConnect = conn->GetTempConnect();

            {
                std::lock_guard<std::mutex> lock(mutex_);
                leasedConnections_.erase(conn.get());
                conn.reset();

                std::shared_ptr<Connection> replacement(factory_ ? factory_(tempConnect) : nullptr);
                if (!replacement)
                {
                    Utils::Out::Release::outErr("归还的连接重连失败");
                    return;
                }
                leasedConnections_.insert_or_assign(replacement.get(), std::weak_ptr<Connection>(replacement));
                conn = std::move(replacement);
            }
        }

        WaitCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = leasedConnections_.find(conn.get());
            if (it == leasedConnections_.end())
            {
                Utils::Out::Release::outErr("归还连接时借出记录已失效");
                return;
            }
            if (!waitQueue_.empty())
            {
                cb = std::move(waitQueue_.front());
                waitQueue_.pop();
            }
            else
            {
                conn->SetUpdateLastTime();
                leasedConnections_.erase(it);
                idleQueue_.push(std::move(conn));
                return;
            }
        }

        if (cb)
        {
            cb(std::move(conn)); // 借出记录转移给等待回调，回调返回后由回调负责归还
        }
    }

    bool DbPool::WaitForConnection(WaitCallback cb)
    {
        if (!cb)
        {
            return false;
        }

        std::shared_ptr<Connection> conn;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            PurgeExpiredConnectionsLocked();

            if (!idleQueue_.empty())
            {
                conn = std::move(idleQueue_.front());
                idleQueue_.pop();
                leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
            }
            else
            {
                if (waitQueue_.size() >= config_.waitQueueMax)
                {
                    Utils::Out::Release::outMsg("等待队列已满，拒绝等待");
                    return false;
                }

                waitQueue_.push(std::move(cb));
                return true;
            }
        }

        cb(std::move(conn));
        return true;
    }

    size_t DbPool::WaitQueueSize()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return waitQueue_.size();
    }

    void DbPool::StopMonitor()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_.store(true);
        }
        monitorCv_.notify_all();
    }

    bool DbPool::shutdown()
    {
        StopMonitor();
        if (monitorThread_.joinable())
        {
            monitorThread_.join();
        }

        std::lock_guard<std::mutex> lock(mutex_);
        while (!idleQueue_.empty())
        {
            idleQueue_.pop();
        }

        while (!waitQueue_.empty())
        {
            waitQueue_.pop();
        }

        PurgeExpiredConnectionsLocked();
        if (!leasedConnections_.empty())
        {
            Utils::Out::Release::outErr("关闭连接池时仍有连接未归还");
            return false;
        }

        Utils::Out::Release::outMsg("连接池已关闭");
        return true;
    }

    void DbPool::MonitorLoop()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stop_.load())
        {
            const int interval = std::max(5, std::min(60, config_.idleTimeoutSeconds / 3));
            monitorCv_.wait_for(lock, std::chrono::seconds(interval), [this]() { return stop_.load(); });

            if (stop_.load())
            {
                break;
            }

            const size_t count = idleQueue_.size();
            for (size_t i = 0; i < count; ++i)
            {
                std::shared_ptr<Connection> conn = std::move(idleQueue_.front());
                idleQueue_.pop();

                if (conn->GetTempConnect() && config_.idleTimeoutSeconds < conn->GetLastSeconds())
                {
                    continue;
                }

                idleQueue_.push(std::move(conn));
            }
            PurgeExpiredConnectionsLocked();
        }
    }
} // namespace Sql
