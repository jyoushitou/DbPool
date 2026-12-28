/// @file        Common/include/QueryResult.h
/// @brief       查询行、查询数据与通用查询结果
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <optional>
#include <string>
#include <vector>

#include "Common.h"
#include "QueryTable.h"

namespace Sql
{
    /// @brief 结果表中的一行数据；NULL 用 std::nullopt 表示
    using QueryRow = std::vector<std::optional<std::string>>;

    /// @brief 查询数据：表结构、列约束与数据行
    struct QueryData
    {
        QueryTable table;           ///< 表结构与列约束
        std::vector<QueryRow> rows; ///< 数据行；无结果集时为空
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
} // namespace Sql
