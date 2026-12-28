/// @file        Common/include/Common.h
/// @brief       数据库公共基础类型：操作结果、字段类型、查询状态、分页、字段值与条件
/// @author      jyoushitou
/// @date        2026-12-28
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>
#include <optional>
#include <string>

namespace Sql
{
    /// @brief 数据库操作的返回结果
    enum class DbResult : int
    {
        Success = 0,      ///< 操作成功
        Failed = 1,       ///< 数据库执行失败
        Disabled = 2,     ///< 接口被开关禁用（例如 DDL）
        NotConnected = 3, ///< 连接尚未建立或已断开
        InvalidParam = 4  ///< 参数校验失败
    };

    /// @brief 数据库字段的数据类型
    enum class DbType : int
    {
        Unknown = 0, ///< 未知类型
        Null,        ///< SQL NULL
        Boolean,     ///< 布尔
        Int8,        ///< 8 位整数
        Int16,       ///< 16 位整数
        Int32,       ///< 32 位整数
        Int64,       ///< 64 位整数
        Float,       ///< 单精度浮点
        Double,      ///< 双精度浮点
        Decimal,     ///< 定点数
        String,      ///< 字符串
        Binary,      ///< 二进制
        Bit,         ///< 位字段
        Date,        ///< 日期
        Time,        ///< 时间
        DateTime,    ///< 日期时间
        Json,        ///< JSON
        Uuid,        ///< UUID / GUID
        Other        ///< 其他类型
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

    /// @brief 分页参数
    struct QueryPage
    {
        std::size_t page = 1;     ///< 页码，从 1 开始
        std::size_t pageSize = 0; ///< 每页行数；0 表示不分页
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
