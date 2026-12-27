/// @file        MySQL/include/MySQL_Pool.h
/// @brief       MySQL 专用连接池：保留原有 MySQLPool API，内部委托 Sql::DbPool
/// @author      jyoushitou
/// @date        2026-10-24
/// @copyright   Copyright (c) 2026

// 防止重复包含
#pragma once

#include <cstddef>
#include <functional>
#include <string>

#include "DbPool.h"
#include "MySQL_Connection.h"

namespace Sql
{
    /// @brief      MySQL 任务回调
    /// @details    接收一条已借出的连接，返回需要回给调用方的字符串
    using MySQLTask = std::function<std::string(Connection*)>;

    /// @class       MySQLPool
    /// @brief       MySQL 连接池（懒汉单例）
    /// @details    连接池通用逻辑由 DbPool 完成，本类只负责保存 MySQL 连接参数并通过 Factory
    ///              创建 MySQL::Connection，对旧使用方保持原有接口。
    class MySQLPool
    {
    public:
        /// @brief      获取连接池实例
        static MySQLPool* GetConnectionPool();

        /// @brief      初始化连接池
        bool init(const std::string ip, unsigned short port, const std::string user, const std::string password,
                  const std::string db, const int connectsize_init, const int connectsize_max,
                  const int connect_timemax, const int connect_timeout, const size_t& wait_queue_max);

        /// @brief      关闭连接池
        bool shutdown();

        /// @brief      等待连接的回调类型
        using WaitCallback = std::function<void(Connection*)>;

        /// @brief      排队等待连接
        bool WaitForConnection(WaitCallback cb);

        /// @brief      获取当前等待队列长度
        size_t WaitQueueSize();

        /// @brief      获取一条连接
        Connection* GetConnection();

        /// @brief      归还连接
        void ReConnection(Connection* conn);

        /// @brief      请求停止监控线程
        void StopMonitor();

    private:
        MySQLPool();
        ~MySQLPool();
        MySQLPool(const MySQLPool&) = delete;
        MySQLPool& operator=(const MySQLPool&) = delete;

        /// @brief      创建一条 MySQL 连接（供 DbPool 的工厂回调调用）
        Connection* CreateConnection(bool TempConnect);

        DbPool pool_;                 ///< 通用连接池实现
        std::string ip;               ///< 服务器 ip 地址
        unsigned short port = 3306;   ///< 服务器端口
        std::string user;             ///< 用户名
        std::string password;         ///< 密码
        std::string db;               ///< 数据库名称
        int connect_timeout = 5;      ///< 连接超时（秒）
    };
} // namespace Sql
