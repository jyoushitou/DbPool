/// @file        SQLite/include/SQLite_Connection.h
/// @brief       SQLite 后端：本地文件连接、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <string>
#include <vector>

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

        /// @brief      向 DbPool 注册 SQLite 备份组件
        /// @note       SQLite 适配组件加载时自动调用，DbPool::init<Connection>() 也会确保注册；
        ///             业务层通常无需直接调用
        static void RegisterBackupComponent();

        /// @brief      检查连接是否可用（执行 SELECT 1）
        bool Ping() override;

        /// @brief      关闭当前连接并释放底层句柄（可重复调用）
        void Close() noexcept override;

        // === SQLite 专属 DDL 扩展 ===

        /// @brief      保留基类的 Create(table, definition)
        using Sql::Connection::Create;

        /// @brief      创建表并追加 SQLite 表级选项
        /// @param[in]  table        表名
        /// @param[in]  definition   列定义与约束，如 "id INTEGER PRIMARY KEY, name TEXT NOT NULL"
        /// @param[in]  tableOptions 表级选项，如 "STRICT"、"WITHOUT ROWID" 或 "STRICT, WITHOUT ROWID"；可为空
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    definition 与 tableOptions 会原样拼接到 SQL，必须来自可信代码
        /// @note       definition 与 tableOptions 会做 DDL 片段安全检查；片段无需以分号结尾
        DbResult Create(const std::string& table, const std::string& definition, const std::string& tableOptions);

        /// @brief      使用 SELECT 结果创建表（CREATE TABLE ... AS SELECT）
        /// @param[in]  table     新表名
        /// @param[in]  selectSql 查询 SQL 片段，如 "SELECT * FROM users"
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    selectSql 会原样拼接到 SQL，必须来自可信代码
        /// @note       selectSql 须为单条 SELECT/WITH 查询；SQLite 的 CTAS 不支持表级选项
        DbResult CreateAs(const std::string& table, const std::string& selectSql);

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

        /// @brief 执行无返回结果的原始 SQL（由基类 QueryNoReturn() 统一上报所属连接池）
        bool QueryNoReturnImpl(const std::string& sql) override;

        /// @brief 查询当前数据库中的所有表名
        bool QueryTableNames(std::vector<std::string>& names) override;

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        sqlite3* db = nullptr; ///< 底层 SQLite 句柄
    };
} // namespace Sql::SQLite
