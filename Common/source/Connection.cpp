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

    long long Connection::GetLastSeconds() const noexcept
    {
        return static_cast<long long>(Utils::Time::computeTime(LastUsedTime));
    }

    void Connection::SetUpdateLastTime() noexcept
    {
        LastUsedTime = Utils::Time::nowTime();
    }
} // namespace Sql
