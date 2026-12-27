/// @file        Common/source/IConnection.cpp
/// @brief       通用连接基类：连接池元数据实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "IConnection.h"

namespace Sql
{
    IConnection::IConnection(bool tempConnect)
        : TempConnect(tempConnect), LastUsedTime(std::chrono::steady_clock::now())
    {
    }

    bool IConnection::GetTempConnect() const noexcept
    {
        return TempConnect;
    }

    long long IConnection::GetLastSeconds() const noexcept
    {
        return std::chrono::duration_cast<std::chrono::seconds>(
                   std::chrono::steady_clock::now() - LastUsedTime)
            .count();
    }

    void IConnection::SetUpdateLastTime() noexcept
    {
        LastUsedTime = std::chrono::steady_clock::now();
    }
} // namespace Sql
