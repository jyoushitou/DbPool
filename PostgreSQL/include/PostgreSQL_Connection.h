/// @file        PostgreSQL/include/PostgreSQL_Connection.h
/// @brief       PostgreSQL 后端：基于 libpq 的连接、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <string>
#include <vector>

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

        std::string sslMode = "prefer";         ///< sslmode 参数（disable / require / verify-full 等）
        std::string applicationName = "dbpool"; ///< application_name 参数
        std::string pgDumpPath = "pg_dump";     ///< 备份使用的 pg_dump 可执行文件或 PATH 中的命令名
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

        /// @brief      向 DbPool 注册 PostgreSQL 备份组件
        /// @note       PostgreSQL 适配组件加载时自动调用，DbPool::init<Connection>() 也会确保注册；
        ///             业务层通常无需直接调用
        static void RegisterBackupComponent();

        /// @brief      检查连接是否可用（执行 SELECT 1）
        bool Ping() override;

        /// @brief      关闭当前连接并释放底层句柄（可重复调用）
        void Close() noexcept override;

        // === PostgreSQL 专属 DDL 扩展 ===

        /// @brief      保留基类的 Create(table, definition)
        using Sql::Connection::Create;

        /// @brief      创建表并追加 PostgreSQL 表级选项
        /// @param[in]  table        表名，可带 schema 前缀，如 "analytics.users"
        /// @param[in]  definition   列定义与约束，如 "id BIGINT PRIMARY KEY, name VARCHAR(64)"
        /// @param[in]  tableOptions 表级选项，如 "WITH (fillfactor=70) TABLESPACE fastspace"；可为空
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    definition 与 tableOptions 会原样拼接到 SQL，必须来自可信代码
        /// @note       definition 与 tableOptions 会做 DDL 片段安全检查；片段无需以分号结尾
        DbResult Create(const std::string& table, const std::string& definition, const std::string& tableOptions);

        /// @brief      使用 SELECT 结果创建表（CREATE TABLE ... AS SELECT）
        /// @param[in]  table        新表名，可带 schema 前缀，如 "analytics.users"
        /// @param[in]  selectSql    查询 SQL 片段，如 "SELECT * FROM users"
        /// @param[in]  tableOptions 表级选项，如 "TABLESPACE fastspace"；可为空
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    selectSql 与 tableOptions 会原样拼接到 SQL，必须来自可信代码
        /// @note       selectSql 须为单条 SELECT/WITH 查询，tableOptions 会做 DDL 片段安全检查；
        ///             片段无需以分号结尾
        DbResult CreateAs(const std::string& table, const std::string& selectSql,
                          const std::string& tableOptions = std::string());

        /// @brief      创建 PostgreSQL schema
        /// @param[in]  schema  schema 名，仅允许不带点号的简单标识符
        /// @param[in]  options 可选的 "AUTHORIZATION <role>"；可为空
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    options 会原样拼接到 SQL，必须来自可信代码
        /// @note       仅允许空或 AUTHORIZATION <role>；IF NOT EXISTS、内嵌 schema_element 等完整语法
        ///             请使用 ExecuteDDL
        DbResult CreateSchema(const std::string& schema, const std::string& options = std::string());

        /// @brief      修改 PostgreSQL schema
        /// @param[in]  schema schema 名，仅允许不带点号的简单标识符
        /// @param[in]  action 修改动作，仅允许 "RENAME TO <new_name>" 或 "OWNER TO <role>"
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    action 会原样拼接到 SQL，必须来自可信代码
        /// @note       role 可为简单标识符或 CURRENT_ROLE / CURRENT_USER / SESSION_USER
        DbResult AlterSchema(const std::string& schema, const std::string& action);

        /// @brief      删除 PostgreSQL schema
        /// @param[in]  schema  schema 名，仅允许不带点号的简单标识符
        /// @param[in]  cascade true 时追加 CASCADE；false 使用默认 RESTRICT
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    CASCADE 会同时删除 schema 内的全部对象
        DbResult DropSchema(const std::string& schema, bool cascade = false);

        /// @brief      检查 PostgreSQL schema 名是否合法
        /// @return     true 合法；false 包含点号或非法字符
        static bool ValidateSchemaName(const std::string& schema);

        /// @brief      检查 CREATE SCHEMA 的 options 是否安全
        /// @return     true 通过；false 不是空或 AUTHORIZATION <role>
        static bool ValidateSchemaOptions(const std::string& options);

        /// @brief      检查 ALTER SCHEMA 的 action 是否安全
        /// @return     true 通过；false 不是 RENAME TO 或 OWNER TO 形式
        static bool ValidateSchemaAction(const std::string& action);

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
        /// @brief      关闭连接（可重复调用）
        void DisConnect();

        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        PGconn* conn = nullptr; ///< 底层 libpq 连接句柄
    };
} // namespace Sql::PostgreSQL
