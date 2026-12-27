/// @file        SQLite/include/SQLite_Connection.h
/// @brief       SQLite 后端：本地文件连接、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <string>

#include <sqlite3.h>

#include "Utils.h"
#include "Connection.h"

namespace Sql::SQLite
{
    /// @brief SQLite 连接参数
    struct Config
    {
        std::string path = ":memory:";      ///< 数据库文件路径，或 ":memory:" / URI
        int busyTimeoutMs = 5000;           ///< busy 等待超时（毫秒）
        int openFlags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE; ///< sqlite3_open_v2 标志
        bool foreignKeys = true;            ///< 是否启用外键约束
    };

    /// @class       Connection
    /// @brief       单条 SQLite 连接
    /// @warning     非线程安全，同一条连接同一时刻只能由一个线程使用
    class Connection final : public Sql::Connection
    {
    public:
        explicit Connection(bool TempConnect);
        ~Connection() override;

        /// @brief      打开 SQLite 数据库
        /// @return     true 成功；false 失败（内部会关闭半开句柄）
        bool Connect(const Config& config);

        /// @brief      检查连接是否可用（执行 SELECT 1）
        bool Ping() override;

        /// @brief      执行不返回结果集的 SQL
        bool QueryNoReturn(const std::string& sql) override;

        /// @brief      获取原始 sqlite3 句柄
        /// @warning    调用方不得自行 sqlite3_close()，所有权仍属于本对象
        sqlite3* GetConn() const noexcept;

        /// @brief      最近一次语句影响的行数
        long long Changes() const noexcept;

        /// @brief      最近一次 INSERT 的 rowid
        long long LastInsertId() const noexcept;

        /// @brief      关闭数据库连接（可重复调用）
        void DisConnect();

    protected:
        /// @brief 将值转义为 SQL 字面量（nullopt 输出 NULL）
        bool QuoteValue(const DbValue& value, std::string& out) const override;

        /// @brief 执行后端原始查询（由基类 Query() 统一做开关检查）
        QueryResult QueryImpl(const std::string& sql) override;

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        sqlite3* db = nullptr; ///< 底层 SQLite 句柄
    };
} // namespace Sql::SQLite
