/// @file        Common/include/QueryResult.h
/// @brief       查询结果、表结构、列约束与数据库值类型
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "DbPoolConfig.h"

namespace Sql
{
    /// @brief 结果表中的一行数据；NULL 用 std::nullopt 表示
    using QueryRow = std::vector<std::optional<std::string>>;

    /// @brief 分页参数
    struct QueryPage
    {
        std::size_t page = 1;     ///< 页码，从 1 开始
        std::size_t pageSize = 0; ///< 每页行数；0 表示不分页
    };

    /// @brief 列默认值的通用存储类型：NULL、布尔、有符号/无符号整数、浮点或字符串
    using QueryDefaultValueType =
        std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double, std::string>;

    /// @brief 列的默认值
    struct QueryDefaultValue
    {
        bool hasDefault = false;     ///< 是否获取到默认值
        QueryDefaultValueType value; ///< 默认值
    };

    /// @brief 列级约束信息（用于后续连接类的值校验）
    struct QueryColumnConstraint
    {
        bool nullable = true;            ///< 是否允许 NULL
        bool primaryKey = false;         ///< 是否属于主键
        bool unique = false;             ///< 是否唯一
        bool autoIncrement = false;      ///< 是否自增
        bool unsignedType = false;       ///< 是否为无符号数值
        std::size_t maxLength = 0;       ///< 最大长度；0 表示未限制或未知
        unsigned int decimals = 0;       ///< 小数位数
        QueryDefaultValue defaultValue;  ///< 默认值
    };

    /// @brief 查询结果中的表结构：列名、各列数据类型与列约束
    struct QueryTable
    {
        std::string name;                 ///< 表名；从查询结果无法确定时为空
        std::vector<std::string> columns; ///< 列名
        std::vector<DbType> formats;      ///< 各列的数据类型，顺序与 columns 一致
        std::vector<QueryColumnConstraint> constraints; ///< 各列约束，顺序与 columns 一致
    };

    /// @brief 查询数据：表结构、列约束与数据行
    struct QueryData
    {
        QueryTable table;           ///< 表结构与列约束
        std::vector<QueryRow> rows; ///< 数据行；无结果集时为空
    };

    /// @brief 查询结果状态码（与 DML / DDL 使用的 DbResult 区分）
    enum class QueryStatus : int
    {
        Success = 0,      ///< 查询成功（空结果集也算成功）
        Failed = 1,       ///< SQL 或数据库驱动执行失败
        Disabled = 2,     ///< 查询接口被开关禁用（例如裸 SQL 查询）
        NotConnected = 3, ///< 连接尚未建立或已断开
        InvalidParam = 4  ///< 查询参数校验失败
    };

    /// @brief 通用查询结果（各数据库适配组件的 Query() 统一返回此类型）
    /// @note  查询接口填充结果时始终保证 ok == (status == QueryStatus::Success)
    struct QueryResult
    {
        bool ok = false;                          ///< SQL 是否执行成功（空结果集也算成功）；等价于 status == QueryStatus::Success
        std::string error;                        ///< 失败原因（ok == false 时有值）
        std::string info;                         ///< 附加信息（数据库返回的提示、命令状态或详细信息；可能为空）
        QueryData data;                           ///< 查询数据；无结果集时为空
        QueryStatus status = QueryStatus::Failed; ///< 查询状态码；未填充时默认为 Failed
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
        Equal,        ///< =
        NotEqual,     ///< <>
        Less,         ///< <
        LessEqual,    ///< <=
        Greater,      ///< >
        GreaterEqual, ///< >=
        Like          ///< LIKE
    };

    /// @brief Where 条件；多个条件按 AND 组合
    struct DbCondition
    {
        std::string column;                  ///< 列名
        DbCompareOp op = DbCompareOp::Equal; ///< 比较运算符
        DbValue value;                       ///< 比较值；Equal / NotEqual 下 nullopt 表示 IS NULL / IS NOT NULL
    };
} // namespace Sql
