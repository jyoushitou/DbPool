/// @file        postgresql_smoke.cpp
/// @brief       PostgreSQL 单连接冒烟测试（不依赖数据库服务）：未连接状态与链接验证
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "PostgreSQL_Connection.h"

#include <cstdio>

int main()
{
    Sql::PostgreSQL::Config config;
    if (config.port != 5432 || config.database.empty())
    {
        std::printf("dbpool postgresql smoke test FAILED: unexpected default config\n");
        return 1;
    }

    Sql::PostgreSQL::Connection conn(true);
    if (conn.IsConnected() || conn.Ping())
    {
        std::printf("dbpool postgresql smoke test FAILED: new connection should be closed\n");
        return 1;
    }

    Sql::QueryResult result = conn.Query("SELECT 1;");
    if (result.ok || result.status != Sql::QueryStatus::NotConnected || result.error.empty())
    {
        std::printf("dbpool postgresql smoke test FAILED: query on closed connection should fail\n");
        return 1;
    }

    std::printf("dbpool postgresql smoke test passed\n");
    return 0;
}
