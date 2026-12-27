/// @file        MySQL/source/MySQL_Pool.cpp
/// @brief       MySQL 专用连接池：参数保存与工厂适配，通用池逻辑委托给 Sql::DbPool
/// @author      jyoushitou
/// @date        2026-10-24
/// @copyright   Copyright (c) 2026

#include "MySQL_Pool.h"

namespace Sql
{
    MySQLPool* MySQLPool::GetConnectionPool()
    {
        static MySQLPool pool;
        return &pool;
    }

    MySQLPool::MySQLPool() = default;

    MySQLPool::~MySQLPool() = default;

    bool MySQLPool::init(const std::string ip, unsigned short port, const std::string user, const std::string password,
                         const std::string db, const int connectsize_init, const int connectsize_max,
                         const int connect_timemax, const int connect_timeout, const size_t& wait_queue_max)
    {
        this->ip = ip;
        this->port = port;
        this->user = user;
        this->password = password;
        this->db = db;
        this->connect_timeout = connect_timeout;

        DbPool::Config config;
        config.initSize = connectsize_init;
        config.maxSize = connectsize_max;
        config.idleTimeoutSeconds = connect_timemax;
        config.waitQueueMax = wait_queue_max;

        return pool_.init(config,
                          [this](bool tempConnect) -> IConnection* { return CreateConnection(tempConnect); });
    }

    bool MySQLPool::shutdown()
    {
        return pool_.shutdown();
    }

    bool MySQLPool::WaitForConnection(WaitCallback cb)
    {
        if (!cb)
        {
            return false;
        }

        return pool_.WaitForConnection(
            [cb = std::move(cb)](IConnection* conn) { cb(static_cast<Connection*>(conn)); });
    }

    size_t MySQLPool::WaitQueueSize()
    {
        return pool_.WaitQueueSize();
    }

    Connection* MySQLPool::GetConnection()
    {
        return static_cast<Connection*>(pool_.GetConnection());
    }

    void MySQLPool::ReConnection(Connection* conn)
    {
        pool_.ReConnection(conn);
    }

    void MySQLPool::StopMonitor()
    {
        pool_.StopMonitor();
    }

    Connection* MySQLPool::CreateConnection(bool TempConnect)
    {
        Connection* conn = new Connection(TempConnect);
        if (!conn->Connect(ip, port, user, password, db, static_cast<unsigned int>(connect_timeout)))
        {
            delete conn;
            return nullptr;
        }

        if (!conn->GetConn())
        {
            delete conn;
            return nullptr;
        }

        return conn;
    }
} // namespace Sql
