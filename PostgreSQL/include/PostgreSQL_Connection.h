/// @file        PostgreSQL/include/PostgreSQL_Connection.h
/// @brief       PostgreSQL 后端：基于 libpq 的连接、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <string>

#include <libpq-fe.h>

#include "Utils.h"
#include "Connection.h"
#include "QueryResult.h"

namespace Sql::PostgreSQL
{
    /// @brief PostgreSQL 连接参数
    struct Config
    {
        std::string host = "127.0.0.1";          ///< 主机地址
        unsigned short port = 5432;              ///< 端口
        std::string user;                        ///< 用户名
        std::string password;                    ///< 密码
        std::string database = "postgres";       ///< 数据库名
        unsigned int connectTimeoutSeconds = 5;  ///< 建连超时（秒）
        std::string sslMode = "prefer";          ///< sslmode 参数（disable / require / verify-full 等）
        std::string applicationName = "dbpool";  ///< application_name 参数
    };

    /// @class       Connection
    /// @brief       单条 PostgreSQL 连接
    /// @warning     非线程安全，同一条连接同一时刻只能由一个线程使用
    class Connection final : public Sql::Connection
    {
    public:
        explicit Connection(bool TempConnect);
        ~Connection() override;

        /// @brief      建立 PostgreSQL 连接
        /// @return     true 成功；false 失败（内部已释放 PGconn）
        bool Connect(const Config& config);

        /// @brief      检查连接是否可用（执行 SELECT 1）
        bool Ping() override;

        /// @brief      执行不返回结果集的 SQL
        bool QueryNoReturn(const std::string& sql) override;

        /// @brief      执行 SQL 并返回通用结果集
        QueryResult Query(const std::string& sql) override;

        /// @brief      执行有返回结果的语句（libpq 原生结果）
        /// @return     PGresult*；失败或无结果集时返回 nullptr
        /// @warning    调用方必须 PQclear() 释放返回的结果
        PGresult* QueryReturn(const std::string& sql);

        /// @brief      获取原始 libpq 连接句柄
        /// @warning    调用方不得自行 PQfinish()，所有权仍属于本对象
        PGconn* GetConn() const noexcept;

        /// @brief      是否已连接到数据库
        bool IsConnected() const noexcept;

        /// @brief      关闭连接（可重复调用）
        void DisConnect();

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        PGconn* conn = nullptr; ///< 底层 libpq 连接句柄
        bool connecting = false; ///< 是否已连接
    };
} // namespace Sql::PostgreSQL
