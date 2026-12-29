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
    DbPool::~DbPool()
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
        ownedConnections_.clear();
        connectionCount_ = 0;
        while (!waitQueue_.empty())
        {
            waitQueue_.pop();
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
            if (connectionCount_ != 0 || !idleQueue_.empty())
            {
                Utils::Out::Release::outErr("连接池仍有连接未释放，无法重新初始化");
                return false;
            }
        }

        std::vector<std::shared_ptr<Connection>> created;
        created.reserve(static_cast<size_t>(config.initSize));
        for (int i = 0; i < config.initSize; ++i)
        {
            Connection* conn = factory(false);
            if (!conn)
            {
                Utils::Out::Release::outErr("创建连接失败，准备重试一次");
                conn = factory(false);
            }

            if (!conn)
            {
                Utils::Out::Release::outErr("连接池初始化失败");
                return false;
            }

            created.emplace_back(conn);
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            factory_ = std::move(factory);
            config_ = config;
            for (const std::shared_ptr<Connection>& conn : created)
            {
                Connection* raw = conn.get();
                ownedConnections_.emplace(raw, conn);
                idleQueue_.push(raw);
                ++connectionCount_;
            }
            stop_.store(false);
        }

        monitorThread_ = std::thread(&DbPool::MonitorLoop, this);
        Utils::Out::Release::outMsg("连接池初始化完成，预创建连接数：" + std::to_string(config.initSize));
        return true;
    }

    Connection* DbPool::GetConnection()
    {
        std::unique_lock<std::mutex> lock(mutex_);

        if (!idleQueue_.empty())
        {
            Connection* conn = idleQueue_.front();
            idleQueue_.pop();
            return conn;
        }

        if (factory_ && connectionCount_ < config_.maxSize)
        {
            Connection* conn = factory_(true);
            if (conn)
            {
                return AdoptConnectionLocked(conn);
            }
        }

        return nullptr;
    }

    Connection* DbPool::AdoptConnectionLocked(Connection* conn)
    {
        if (conn == nullptr)
        {
            return nullptr;
        }

        std::shared_ptr<Connection> owned(conn);
        ownedConnections_.emplace(conn, std::move(owned));
        ++connectionCount_;
        return conn;
    }

    void DbPool::DestroyConnectionLocked(Connection* conn)
    {
        const auto it = ownedConnections_.find(conn);
        if (it == ownedConnections_.end())
        {
            return;
        }

        std::shared_ptr<Connection> owned = std::move(it->second);
        ownedConnections_.erase(it);
        if (connectionCount_ > 0)
        {
            --connectionCount_;
        }
    }

    void DbPool::ReConnection(Connection* conn)
    {
        if (!conn)
        {
            Utils::Out::Release::outErr("归还了空连接");
            return;
        }

        if (!conn->Ping())
        {
            Utils::Out::Release::outMsg("归还的连接不可用，准备销毁并重建");
            const bool tempConnect = conn->GetTempConnect();

            {
                std::lock_guard<std::mutex> lock(mutex_);
                DestroyConnectionLocked(conn);
                conn = nullptr;

                Connection* replacement = factory_ ? factory_(tempConnect) : nullptr;
                if (!replacement)
                {
                    Utils::Out::Release::outErr("归还的连接重连失败");
                    return;
                }
                conn = AdoptConnectionLocked(replacement);
            }
        }

        WaitCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!waitQueue_.empty())
            {
                cb = std::move(waitQueue_.front());
                waitQueue_.pop();
            }
            else
            {
                conn->SetUpdateLastTime();
                idleQueue_.push(conn);
                return;
            }
        }

        if (cb)
        {
            cb(conn); // 所有权交给等待者，回调返回后不能再访问 conn
        }
    }

    bool DbPool::WaitForConnection(WaitCallback cb)
    {
        if (!cb)
        {
            return false;
        }

        Connection* conn = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);

            if (!idleQueue_.empty())
            {
                conn = idleQueue_.front();
                idleQueue_.pop();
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

        cb(conn);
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
            Connection* conn = idleQueue_.front();
            idleQueue_.pop();
            DestroyConnectionLocked(conn);
        }

        while (!waitQueue_.empty())
        {
            waitQueue_.pop();
        }

        if (connectionCount_ != 0)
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
            monitorCv_.wait_for(lock, std::chrono::seconds(interval),
                                [this]() { return stop_.load(); });

            if (stop_.load())
            {
                break;
            }

            const size_t count = idleQueue_.size();
            for (size_t i = 0; i < count; ++i)
            {
                Connection* conn = idleQueue_.front();
                idleQueue_.pop();

                if (conn->GetTempConnect() && config_.idleTimeoutSeconds < conn->GetLastSeconds())
                {
                    DestroyConnectionLocked(conn);
                    continue;
                }

                idleQueue_.push(conn);
            }
        }
    }
} // namespace Sql
