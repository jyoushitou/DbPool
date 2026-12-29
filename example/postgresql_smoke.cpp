/// @file        postgresql_smoke.cpp
/// @brief       PostgreSQL 单连接冒烟测试（不依赖数据库服务）：未连接状态与链接验证
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "PostgreSQL_Connection.h"

#include <cstdio>
#include <string>

int main()
{
    Sql::PostgreSQL::Config config;
    if (config.port != 5432 || config.database.empty())
    {
        std::printf("dbpool postgresql smoke test FAILED: unexpected default config\n");
        return 1;
    }

    if (!Sql::PostgreSQL::Connection::ValidateSchemaName("analytics") ||
        Sql::PostgreSQL::Connection::ValidateSchemaName("analytics.users") ||
        !Sql::PostgreSQL::Connection::ValidateSchemaOptions("") ||
        !Sql::PostgreSQL::Connection::ValidateSchemaOptions("AUTHORIZATION postgres") ||
        !Sql::PostgreSQL::Connection::ValidateSchemaOptions("authorization CURRENT_USER") ||
        Sql::PostgreSQL::Connection::ValidateSchemaOptions("AUTHORIZATION postgres CREATE TABLE x(id BIGINT)") ||
        Sql::PostgreSQL::Connection::ValidateSchemaOptions("AUTHORIZATION postgres; DROP TABLE users") ||
        !Sql::PostgreSQL::Connection::ValidateSchemaAction("RENAME TO archive") ||
        !Sql::PostgreSQL::Connection::ValidateSchemaAction("owner to CURRENT_USER") ||
        Sql::PostgreSQL::Connection::ValidateSchemaAction("SET search_path TO archive") ||
        Sql::PostgreSQL::Connection::ValidateSchemaAction("OWNER TO postgres; DROP TABLE users") ||
        Sql::PostgreSQL::Connection::ValidateSchemaAction("OWNER TO postgres extra"))
    {
        std::printf("dbpool postgresql smoke test FAILED: schema safety validators returned unexpected result\n");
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

    if (conn.Create("users", "id BIGINT PRIMARY KEY", "WITH (fillfactor=70)") != Sql::DbResult::NotConnected ||
        conn.CreateAs("users_backup", "SELECT * FROM users", "TABLESPACE fastspace") !=
            Sql::DbResult::NotConnected ||
        conn.Create("analytics.users", "id BIGINT PRIMARY KEY", "WITH (fillfactor=70)") !=
            Sql::DbResult::NotConnected ||
        conn.CreateAs("analytics.users_backup", "SELECT * FROM analytics.users") !=
            Sql::DbResult::NotConnected ||
        conn.ExecuteDDL("DROP TABLE users;") != Sql::DbResult::NotConnected)
    {
        std::printf("dbpool postgresql smoke test FAILED: DDL extensions on closed connection should fail\n");
        return 1;
    }
    if (conn.CreateSchema("analytics", "AUTHORIZATION postgres") != Sql::DbResult::NotConnected ||
        conn.AlterSchema("analytics", "RENAME TO archive") != Sql::DbResult::NotConnected ||
        conn.DropSchema("analytics") != Sql::DbResult::NotConnected ||
        conn.DropSchema("analytics", true) != Sql::DbResult::NotConnected)
    {
        std::printf("dbpool postgresql smoke test FAILED: schema DDL on closed connection should fail\n");
        return 1;
    }
    if (conn.Create("bad;table", "id BIGINT", "WITH (fillfactor=70)") != Sql::DbResult::InvalidParam ||
        conn.Create("users", "", "WITH (fillfactor=70)") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("users_backup", "", "") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("users_backup", "SELECT 1", std::string("TABLESPACE fastspace") + '\0') !=
            Sql::DbResult::InvalidParam ||
        conn.CreateSchema("analytics.archive") != Sql::DbResult::InvalidParam ||
        conn.CreateSchema("bad;schema") != Sql::DbResult::InvalidParam ||
        conn.CreateSchema("analytics", std::string("AUTHORIZATION postgres") + '\0') !=
            Sql::DbResult::InvalidParam ||
        conn.AlterSchema("analytics", "") != Sql::DbResult::InvalidParam ||
        conn.DropSchema("") != Sql::DbResult::InvalidParam ||
        conn.Create("users", "id BIGINT; DROP TABLE users", "WITH (fillfactor=70)") !=
            Sql::DbResult::InvalidParam ||
        conn.CreateAs("users_backup", "DELETE FROM users", "") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("users_backup", "SELECT 1; DROP TABLE users", "") != Sql::DbResult::InvalidParam ||
        conn.CreateSchema("analytics", "AUTHORIZATION postgres; DROP TABLE users") !=
            Sql::DbResult::InvalidParam ||
        conn.CreateSchema("analytics", "AUTHORIZATION postgres CREATE TABLE x(id BIGINT)") !=
            Sql::DbResult::InvalidParam ||
        conn.AlterSchema("analytics", "OWNER TO postgres; DROP TABLE users") !=
            Sql::DbResult::InvalidParam ||
        conn.AlterSchema("analytics", "SET search_path TO archive") != Sql::DbResult::InvalidParam ||
        conn.ExecuteDDL("DROP TABLE users; DROP TABLE other;") != Sql::DbResult::InvalidParam ||
        conn.ExecuteDDL("DROP TABLE users; -- comment") != Sql::DbResult::InvalidParam)
    {
        std::printf("dbpool postgresql smoke test FAILED: DDL extensions should reject invalid parameters\n");
        return 1;
    }
    conn.SetDDLEnabled(false);
    if (conn.Create("users", "id BIGINT", "WITH (fillfactor=70)") != Sql::DbResult::Disabled ||
        conn.CreateAs("users_backup", "SELECT * FROM users") != Sql::DbResult::Disabled ||
        conn.CreateSchema("analytics") != Sql::DbResult::Disabled ||
        conn.AlterSchema("analytics", "RENAME TO archive") != Sql::DbResult::Disabled ||
        conn.DropSchema("analytics", true) != Sql::DbResult::Disabled)
    {
        std::printf("dbpool postgresql smoke test FAILED: DDL extensions should respect SetDDLEnabled(false)\n");
        return 1;
    }
    conn.SetDDLEnabled(true);

    std::printf("dbpool postgresql smoke test passed\n");
    return 0;
}
