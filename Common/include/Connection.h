/// @file        Common/include/Connection.h
/// @brief       通用数据库连接基类与通用查询结果
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <ctime>
#include <optional>
#include <string>
#include <vector>

#include "DbPoolConfig.h"

namespace Sql
{
    /// @brief 一行结果：列顺序与 QueryResult::columns 一致；NULL 用 std::nullopt 表示
    using QueryRow = std::vector<std::optional<std::string>>;

    /// @brief 通用查询结果（各数据库适配组件的 Query() 统一返回此类型）
    struct QueryResult
    {
        bool ok = false;                    ///< SQL 是否执行成功（空结果集也算成功）
        std::string error;                  ///< 失败原因（ok == false 时有值）
        std::vector<std::string> columns;   ///< 列名
        std::vector<QueryRow> rows;         ///< 结果行；无结果集的语句 rows 为空
    };

    /// @brief 字段值；std::nullopt 表示 SQL NULL
    using DbValue = std::optional<std::string>;

    /// @brief 列名与列值
    struct DbFieldValue
    {
        std::string column; ///< 列名
        DbValue value;      ///< 列值；std::nullopt 表示 NULL
    };

    /// @brief 条件比较运算符
    enum class DbCompareOp
    {
        Equal,         ///< =
        NotEqual,      ///< <>
        Less,          ///< <
        LessEqual,     ///< <=
        Greater,       ///< >
        GreaterEqual,  ///< >=
        Like           ///< LIKE
    };

    /// @brief Where 条件；多个条件按 AND 组合
    struct DbCondition
    {
        std::string column;                   ///< 列名
        DbCompareOp op = DbCompareOp::Equal;  ///< 比较运算符
        DbValue value;                        ///< 比较值；Equal / NotEqual 下 nullopt 表示 IS NULL / IS NOT NULL
    };

    /// @class       Connection
    /// @brief       通用单连接基类（单连接对象的基类）
    /// @details     保存连接池需要的公共元数据（临时连接标记、最后使用时间），并约定
    ///              各数据库适配组件都必须实现的 Ping / 执行 / 查询接口，并提供基于 QueryNoReturn 的
    ///              通用 Insert / Update / Delete / DeleteWhere 与 ExecuteDDL 辅助接口。
    /// @warning     非线程安全，同一条连接同一时刻只能由一个线程使用
    class Connection
    {
    public:
        /// @brief      构造函数
        /// @param[in]  tempConnect true 临时连接（可被监控线程空闲回收）；false 常驻连接
        explicit Connection(bool tempConnect);

        virtual ~Connection() = default;

        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        /// @brief      检查连接是否仍可用
        /// @return     true 正常；false 已断开或检测失败
        /// @note       失败时后端应把自身状态置为未连接
        virtual bool Ping() = 0;

        /// @brief      执行不返回结果集的 SQL
        /// @param[in]  sql 完整 SQL
        /// @return     true 执行成功；false 未连接或执行失败
        virtual bool QueryNoReturn(const std::string& sql) = 0;

        /// @brief      执行 SQL 并返回通用结果
        /// @param[in]  sql 完整 SQL
        /// @return     通用查询结果；失败时 ok 为 false 且 error 有原因
        QueryResult Query(const std::string& sql);

        /// @brief      设置是否允许直接使用 Query(sql) 执行裸 SQL
        /// @param[in]  enabled true 允许；false 禁止
        void SetRawQueryEnabled(bool enabled) noexcept;

        /// @brief      是否允许直接使用 Query(sql) 执行裸 SQL
        bool IsRawQueryEnabled() const noexcept;

        /// @brief      插入一行数据
        /// @param[in]  table  表名；只允许简单标识符（可带点号分隔的 schema）
        /// @param[in]  fields 列名与列值列表
        /// @return     Success / Failed / NotConnected / InvalidParam
        /// @warning    表名和列名会做标识符校验，值由适配组件转义为 SQL 字面量
        virtual DbResult Insert(const std::string& table, const std::vector<DbFieldValue>& fields);

        /// @brief      更新满足条件的数据
        /// @param[in]  table      表名
        /// @param[in]  fields     列名与新值列表
        /// @param[in]  conditions 非空条件列表，多个条件按 AND 组合
        /// @return     Success / Failed / NotConnected / InvalidParam
        /// @warning    表名和列名会做标识符校验，值由适配组件转义为 SQL 字面量
        virtual DbResult Update(const std::string& table, const std::vector<DbFieldValue>& fields,
                                const std::vector<DbCondition>& conditions);

        /// @brief      删除表内全部数据
        /// @param[in]  table 表名；只允许简单标识符（可带点号分隔的 schema）
        /// @return     Success / Failed / NotConnected / InvalidParam
        /// @warning    删除全表数据且不可恢复
        virtual DbResult Delete(const std::string& table);

        /// @brief      按条件删除数据
        /// @param[in]  table      表名
        /// @param[in]  conditions 非空条件列表，多个条件按 AND 组合
        /// @return     Success / Failed / NotConnected / InvalidParam
        /// @warning    表名和列名会做标识符校验，值由适配组件转义为 SQL 字面量
        virtual DbResult DeleteWhere(const std::string& table, const std::vector<DbCondition>& conditions);

        /// @brief      创建表
        /// @param[in]  table      表名
        /// @param[in]  definition 列定义与约束，如 "id INTEGER PRIMARY KEY, name TEXT"
        /// @return     操作结果（Success / Failed / Disabled / NotConnected / InvalidParam）
        /// @warning    definition 是 DDL SQL 片段，必须来自可信代码
        virtual DbResult Create(const std::string& table, const std::string& definition);

        /// @brief      修改表结构
        /// @param[in]  table  表名
        /// @param[in]  action 修改动作，如 "ADD COLUMN age INTEGER"
        /// @return     操作结果（Success / Failed / Disabled / NotConnected / InvalidParam）
        /// @warning    action 是 DDL SQL 片段，必须来自可信代码
        virtual DbResult Alter(const std::string& table, const std::string& action);

        /// @brief      删除表
        /// @param[in]  table 表名
        /// @return     操作结果（Success / Failed / Disabled / NotConnected）
        /// @warning    删除表及其中全部数据且不可恢复；SQL 片段直接拼接
        virtual DbResult Drop(const std::string& table);

        /// @brief      执行 DDL 语句（CREATE / ALTER / DROP / TRUNCATE 等）
        /// @param[in]  sql 完整 DDL SQL
        /// @return     操作结果（Success / Failed / Disabled / NotConnected / InvalidParam）
        /// @note       仅在 DDL 已启用时执行；QueryNoReturn 不受该开关限制
        virtual DbResult ExecuteDDL(const std::string& sql);

        /// @brief      设置是否允许通过 ExecuteDDL 执行 DDL
        /// @param[in]  enabled true 允许；false 禁止
        void SetDDLEnabled(bool enabled) noexcept;

        /// @brief      DDL 接口当前是否可用
        bool IsDDLEnabled() const noexcept;

        /// @brief      获取连接类型
        /// @return     true 临时连接；false 常驻连接
        bool GetTempConnect() const noexcept;

        /// @brief      是否已连接到数据库
        bool IsConnected() const noexcept;

        /// @brief      获取距最后一次使用的秒数
        /// @return     空闲秒数
        long long GetLastSeconds() const noexcept;

        /// @brief      刷新最后使用时间
        void SetUpdateLastTime() noexcept;

    protected:
        /// @brief 校验简单标识符（字母/数字/下划线，可带点号分隔的 schema）
        static bool ValidateIdentifier(const std::string& name);

        /// @brief 校验逗号分隔的标识符列表；allowStar 为 true 时允许单个 "*"
        static bool ValidateIdentifierList(const std::string& list, bool allowStar = false);

        /// @brief 校验并构造 WHERE 条件 SQL（多个条件按 AND 组合）
        DbResult BuildConditionsSql(const std::vector<DbCondition>& conditions, std::string& out) const;

        /// @brief 将值转义为 SQL 字面量（nullopt 输出 NULL）；失败返回 false
        virtual bool QuoteValue(const DbValue& value, std::string& out) const = 0;

        /// @brief 各后端的原始查询实现（由基类 Query() 统一做开关检查）
        virtual QueryResult QueryImpl(const std::string& sql) = 0;

        bool TempConnect;                                      ///< 连接类型：true 临时连接
        std::time_t LastUsedTime;                               ///< 最后一次使用时间（Utils::Time 时间戳）
        bool Connecting = false;                                ///< 是否已连接

    private:
        bool ddlEnabled_ = true;                                ///< 是否允许通过 ExecuteDDL 执行 DDL
        bool rawQueryEnabled_ = true;                           ///< 是否允许直接使用 Query 执行裸 SQL
    };
} // namespace Sql
