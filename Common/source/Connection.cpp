/// @file        Common/source/Connection.cpp
/// @brief       通用连接基类：连接池元数据实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "Connection.h"

namespace Sql
{
    Connection::Connection(bool tempConnect)
        : TempConnect(tempConnect), LastUsedTime(std::chrono::steady_clock::now())
    {
    }

    bool Connection::GetTempConnect() const noexcept
    {
        return TempConnect;
    }

    long long Connection::GetLastSeconds() const noexcept
    {
        return std::chrono::duration_cast<std::chrono::seconds>(
                   std::chrono::steady_clock::now() - LastUsedTime)
            .count();
    }

    void Connection::SetUpdateLastTime() noexcept
    {
        LastUsedTime = std::chrono::steady_clock::now();
    }
} // namespace Sql
