/// @file        sqlite_smoke.cpp
/// @brief       SQLite 单连接冒烟测试：临时文件数据库的打开/建表/插入/查询/关闭/重连
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "SQLite_Connection.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

namespace
{
    int Fail(const char* what)
    {
        std::printf("dbpool sqlite smoke test FAILED: %s\n", what);
        return 1;
    }
} // namespace

int main()
{
    namespace fs = std::filesystem;
    // 用当前工作目录下的唯一文件名：某些 Windows 环境下未签名的测试 exe 对系统临时目录没有写权限
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dbPath = fs::current_path() / ("dbpool_sqlite_smoke_" + std::to_string(suffix) + ".db");
    std::error_code ec;
    fs::remove(dbPath, ec);

    Sql::SQLite::Config config;
    config.path = dbPath.string();
    config.busyTimeoutMs = 3000;
    config.foreignKeys = true;

    Sql::SQLite::Connection conn(true);
    if (!conn.Connect(config))
    {
        return Fail("Connect() failed");
    }

    if (!conn.QueryNoReturn(
            "CREATE TABLE users (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, score INTEGER);"))
    {
        return Fail("CREATE TABLE failed");
    }
    if (!conn.QueryNoReturn("INSERT INTO users (name, score) VALUES ('alice', 10);") || conn.Changes() != 1)
    {
        return Fail("first INSERT failed");
    }
    if (!conn.QueryNoReturn("INSERT INTO users (name, score) VALUES ('bob', 20);") || conn.Changes() != 1)
    {
        return Fail("second INSERT failed");
    }
    if (!conn.QueryNoReturn("INSERT INTO users (name, score) VALUES ('carol', NULL);") || conn.LastInsertId() != 3)
    {
        return Fail("third INSERT failed");
    }

    Sql::QueryResult result = conn.Query("SELECT id, name, score FROM users ORDER BY id;");
    if (!result.ok)
    {
        return Fail(("SELECT failed: " + result.error).c_str());
    }
    if (result.data.table.columns.size() != 3 || result.data.table.columns[0] != "id" ||
        result.data.table.columns[1] != "name" || result.data.table.columns[2] != "score")
    {
        return Fail("unexpected column names");
    }
    if (result.data.table.formats.size() != 3 || result.data.table.formats[0] != Sql::DbType::Int32 ||
        result.data.table.formats[1] != Sql::DbType::String || result.data.table.formats[2] != Sql::DbType::Int32)
    {
        return Fail("unexpected column data formats");
    }
    if (result.data.table.constraints.size() != 3 || !result.data.table.constraints[0].primaryKey ||
        !result.data.table.constraints[0].autoIncrement || result.data.table.constraints[1].nullable ||
        !result.data.table.constraints[2].nullable)
    {
        return Fail("unexpected column constraints");
    }
    if (result.data.rows.size() != 3)
    {
        return Fail("unexpected row count");
    }
    if (!result.data.rows[0][0].has_value() || *result.data.rows[0][0] != "1" ||
        !result.data.rows[0][1].has_value() || *result.data.rows[0][1] != "alice" ||
        !result.data.rows[0][2].has_value() || *result.data.rows[0][2] != "10")
    {
        return Fail("unexpected first row");
    }
    if (!result.data.rows[1][1].has_value() || *result.data.rows[1][1] != "bob")
    {
        return Fail("unexpected second row");
    }
    if (result.data.rows[2][2].has_value())
    {
        return Fail("NULL value was not preserved");
    }

    Sql::QueryResult empty = conn.Query("SELECT id, name FROM users WHERE id < 0;");
    if (!empty.ok || empty.data.table.columns.size() != 2 || empty.data.table.columns[0] != "id" ||
        empty.data.table.columns[1] != "name" || empty.data.table.formats.size() != 2 ||
        empty.data.table.formats[0] != Sql::DbType::Int32 || empty.data.table.formats[1] != Sql::DbType::String ||
        empty.data.table.constraints.size() != 2 || !empty.data.table.constraints[0].primaryKey || !empty.data.rows.empty())
    {
        return Fail("empty result set did not keep the column metadata or had unexpected rows");
    }

    Sql::QueryResult noResult = conn.Query("UPDATE users SET score = score WHERE id < 0;");
    if (!noResult.ok || !noResult.data.table.columns.empty() || !noResult.data.table.formats.empty() ||
        !noResult.data.table.constraints.empty() || !noResult.data.rows.empty())
    {
        return Fail("statement without result set should have empty table metadata and rows");
    }

    if (!conn.Ping())
    {
        return Fail("Ping() failed on an open SQLite connection");
    }

    conn.DisConnect();
    if (conn.Ping())
    {
        return Fail("Ping() should fail after DisConnect()");
    }

    if (!conn.Connect(config))
    {
        return Fail("reconnect failed");
    }
    Sql::QueryResult count = conn.Query("SELECT COUNT(*) FROM users;");
    if (!count.ok || count.data.table.formats.size() != 1 || count.data.table.formats[0] != Sql::DbType::Int32 ||
        count.data.rows.size() != 1 || !count.data.rows[0][0].has_value() || *count.data.rows[0][0] != "3")
    {
        return Fail("query after reconnect failed");
    }
    conn.DisConnect();

    fs::remove(dbPath, ec);
    std::printf("dbpool sqlite smoke test passed\n");
    return 0;
}
