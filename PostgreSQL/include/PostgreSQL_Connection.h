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
#include "DbPoolConfig.h"

namespace Sql::PostgreSQL
{
    /// @brief PostgreSQL 连接参数
    /// @details 继承公共的地址、端口、账号、密码、数据库名和建连超时，补充 PostgreSQL 专属选项
    struct Config : Sql::ConnectionConfig
    {
        /// @brief 设置 PostgreSQL 默认端口 5432 与默认数据库 postgres
        Config()
        {
            port = 5432;
            database = "postgres";
        }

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

        /// @brief      获取原始 libpq 连接句柄
        /// @warning    调用方不得自行 PQfinish()，所有权仍属于本对象
        PGconn* GetConn() const noexcept;

        /// @brief      关闭连接（可重复调用）
        void DisConnect();

    protected:
        /// @brief 将值转义为 SQL 字面量（nullopt 输出 NULL）
        bool QuoteValue(const DbValue& value, std::string& out) const override;

        /// @brief 执行后端原始查询（由基类 Query() 统一做开关检查）
        QueryResult QueryImpl(const std::string& sql) override;

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        /// @brief      执行有返回结果的语句，取得 libpq 原生结果集（内部使用）
        /// @return     PGresult*；失败或无结果集时返回 nullptr
        /// @warning    结果集需调用方 PQclear() 释放
        PGresult* QueryReturn(const std::string& sql);

        PGconn* conn = nullptr; ///< 底层 libpq 连接句柄
    };
} // namespace Sql::PostgreSQL
