/// @file        Common/include/QueryResult.h
/// @brief       后端无关的查询结果
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <optional>
#include <string>
#include <vector>

namespace Sql
{
    /// @brief 一行结果：列顺序与 QueryResult::columns 一致；NULL 用 std::nullopt 表示
    using QueryRow = std::vector<std::optional<std::string>>;

    /// @brief 通用查询结果（MySQL / SQLite / PostgreSQL 的 Query() 统一返回此类型）
    struct QueryResult
    {
        bool ok = false;                    ///< SQL 是否执行成功（空结果集也算成功）
        std::string error;                  ///< 失败原因（ok == false 时有值）
        std::vector<std::string> columns;   ///< 列名
        std::vector<QueryRow> rows;         ///< 结果行；无结果集的语句 rows 为空
    };
} // namespace Sql
