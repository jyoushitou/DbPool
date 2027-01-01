/// @file        source/source/DbPoolQuerySupport.h
/// @brief       连接池查询执行、主键条件与 SQL 表名解析的内部辅助接口
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "DbPool.h"

namespace Sql::Detail
{
    /// @brief 自动归还借出连接的 RAII 守卫
    class ConnectionLease
    {
    public:
        ConnectionLease(DbPool& pool, std::shared_ptr<Connection> connection)
            : pool_(pool), connection_(std::move(connection))
        {
        }

        ~ConnectionLease()
        {
            if (connection_)
            {
                pool_.ReConnection(std::move(connection_));
            }
        }

        Connection* operator->() const noexcept
        {
            return connection_.get();
        }

        Connection& operator*() const noexcept
        {
            return *connection_;
        }

        ConnectionLease(const ConnectionLease&) = delete;
        ConnectionLease& operator=(const ConnectionLease&) = delete;

    private:
        DbPool& pool_;
        std::shared_ptr<Connection> connection_;
    };

    /// @brief 表结构与主键列信息
    struct TableKeyInfo
    {
        QueryTable table;
        std::vector<std::string> primaryKeyColumns;
    };

    /// @brief 读取表结构并提取主键列
    bool LoadTableKeyInfo(Connection& connection, const std::string& table, TableKeyInfo& info,
                          std::string& error);

    /// @brief 将主键字段转换为更新/删除条件
    bool BuildPrimaryKeyInput(const TableKeyInfo& info, const std::vector<DbFieldValue>& primaryKey,
                              std::vector<DbValue>& values, std::vector<DbCondition>& conditions,
                              std::string& error);

    /// @brief 构造统一的查询错误结果
    QueryResult MakeQueryError(QueryStatus status, const std::string& error);

    /// @brief 判断 SQL 是否为 SELECT 查询
    bool IsSelectStatement(const std::string& sql);

    /// @brief 从 INSERT / UPDATE / DELETE / TRUNCATE / MERGE 语句中提取目标表名
    bool ExtractModifiedTable(const std::string& sql, std::string& table);
} // namespace Sql::Detail
