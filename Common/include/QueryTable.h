/// @file        Common/include/QueryTable.h
/// @brief       表结构、列约束与列默认值
/// @author      jyoushitou
/// @date        2026-12-28
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "Common.h"

namespace Sql
{
    /// @brief 列默认值的通用存储类型：NULL、布尔、有符号/无符号整数、浮点或字符串
    using QueryDefaultValueType =
        std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double, std::string>;

    /// @brief 列的默认值
    struct QueryDefaultValue
    {
        bool hasDefault = false;     ///< 是否获取到默认值
        QueryDefaultValueType value; ///< 默认值
    };

    /// @brief 列级约束信息（用于连接类的值校验）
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
        std::string name;                              ///< 表名；从查询结果无法确定时为空
        std::vector<std::string> columns;              ///< 列名
        std::vector<DbType> formats;                   ///< 各列的数据类型，顺序与 columns 一致
        std::vector<QueryColumnConstraint> constraints; ///< 各列约束，顺序与 columns 一致
    };

    /// @brief 表名到表结构的无序映射
    using QueryTableMap = std::unordered_map<std::string, QueryTable>;
} // namespace Sql
