/// @file        Common/source/Connection.cpp
/// @brief       通用连接基类：连接池元数据实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "Connection.h"

#include "Utils.h"

namespace Sql
{
    Connection::Connection(bool tempConnect)
        : TempConnect(tempConnect), LastUsedTime(Utils::Time::nowTime())
    {
    }

    bool Connection::GetTempConnect() const noexcept
    {
        return TempConnect;
    }

    bool Connection::IsConnected() const noexcept
    {
        return Connecting;
    }

    QueryResult Connection::Query(const std::string& sql)
    {
        if (!rawQueryEnabled_)
        {
            QueryResult result;
            result.error = "Query 已禁用：不允许直接执行裸 SQL";
            Utils::Out::Release::outErr(result.error);
            return result;
        }

        return QueryImpl(sql);
    }

    void Connection::SetRawQueryEnabled(bool enabled) noexcept
    {
        rawQueryEnabled_ = enabled;
    }

    bool Connection::IsRawQueryEnabled() const noexcept
    {
        return rawQueryEnabled_;
    }

    bool Connection::Insert(const std::string& table, const std::string& columns, const std::string& values)
    {
        return QueryNoReturn("insert into " + table + " (" + columns + ") values (" + values + ");");
    }

    bool Connection::Update(const std::string& table, const std::string& assignments, const std::string& where)
    {
        return QueryNoReturn("update " + table + " set " + assignments + " where " + where);
    }

    bool Connection::Delete(const std::string& table)
    {
        return QueryNoReturn("delete from " + table);
    }

    bool Connection::DeleteWhere(const std::string& table, const std::string& where)
    {
        return QueryNoReturn("delete from " + table + " where " + where);
    }

    bool Connection::Create(const std::string& table, const std::string& definition)
    {
        return ExecuteDDL("create table " + table + " (" + definition + ");");
    }

    bool Connection::Alter(const std::string& table, const std::string& action)
    {
        return ExecuteDDL("alter table " + table + " " + action + ";");
    }

    bool Connection::Drop(const std::string& table)
    {
        return ExecuteDDL("drop table " + table + ";");
    }

    bool Connection::ExecuteDDL(const std::string& sql)
    {
        if (!ddlEnabled_)
        {
            Utils::Out::Release::outErr("DDL 接口已禁用，拒绝执行 DDL");
            return false;
        }

        return QueryNoReturn(sql);
    }

    void Connection::SetDDLEnabled(bool enabled) noexcept
    {
        ddlEnabled_ = enabled;
    }

    bool Connection::IsDDLEnabled() const noexcept
    {
        return ddlEnabled_;
    }

    long long Connection::GetLastSeconds() const noexcept
    {
        return static_cast<long long>(Utils::Time::computeTime(LastUsedTime));
    }

    void Connection::SetUpdateLastTime() noexcept
    {
        LastUsedTime = Utils::Time::nowTime();
    }
} // namespace Sql
