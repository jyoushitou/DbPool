/// @file        sqlserver_smoke.cpp
/// @brief       SQL Server 单连接冒烟测试：未连接状态校验 + 可选本地 ODBC 实测
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "SQLServer_Connection.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace
{
    int Fail(const char* what)
    {
        std::printf("dbpool sqlserver smoke test FAILED: %s\n", what);
        return 1;
    }
} // namespace

int main()
{
    Sql::SQLServer::Config config;
    if (config.port != 1433 || config.driver.empty() || config.connectTimeoutSeconds != 5 ||
        !config.database.empty())
    {
        return Fail("unexpected default config");
    }

    Sql::SQLServer::Connection conn(true);
    if (conn.IsConnected() || conn.Ping())
    {
        return Fail("new connection should be closed");
    }

    Sql::QueryResult closedResult = conn.Query("SELECT 1;");
    if (closedResult.ok || closedResult.status != Sql::QueryStatus::NotConnected || closedResult.error.empty())
    {
        return Fail("query on closed connection should fail");
    }

    if (conn.Create("bad;table", "id INT", "ON [PRIMARY]") != Sql::DbResult::InvalidParam ||
        conn.Create("t", "", "ON [PRIMARY]") != Sql::DbResult::InvalidParam ||
        conn.Create("t", "id INT", "ON [PRIMARY]; DROP TABLE t") != Sql::DbResult::InvalidParam ||
        conn.Create("t", "id INT", std::string("ON [PRIMARY]") + '\0') != Sql::DbResult::InvalidParam ||
        conn.CreateAs("bad;table", "SELECT 1") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("copy", "") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("copy", "DELETE FROM t") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("copy", "WITH cte AS (SELECT 1 AS v) SELECT v FROM cte") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("copy", "SELECT 1", "ON [PRIMARY]; DROP TABLE t") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("copy", "SELECT 1", std::string("ON [PRIMARY]") + '\0') !=
            Sql::DbResult::InvalidParam)
    {
        return Fail("SQL Server DDL extensions accepted invalid parameters");
    }
    if (conn.Create("t", "id INT", "ON [PRIMARY]") != Sql::DbResult::NotConnected ||
        conn.Create("t", "id INT") != Sql::DbResult::NotConnected ||
        conn.CreateAs("copy", "SELECT 1") != Sql::DbResult::NotConnected ||
        conn.CreateAs("copy", "SELECT 1", "ON [PRIMARY]") != Sql::DbResult::NotConnected)
    {
        return Fail("SQL Server DDL extensions should report NotConnected");
    }
    conn.SetDDLEnabled(false);
    if (conn.Create("t", "id INT", "ON [PRIMARY]") != Sql::DbResult::Disabled ||
        conn.CreateAs("copy", "SELECT 1") != Sql::DbResult::Disabled)
    {
        conn.SetDDLEnabled(true);
        return Fail("SQL Server DDL extensions should respect SetDDLEnabled(false)");
    }
    conn.SetDDLEnabled(true);

    // 可选真实 SQL Server 实测：设置 DBPOOL_SQLSERVER_LIVE=1 后使用 Windows 集成认证连接。
    // 默认使用本机共享内存 lpc:localhost；可设置 DBPOOL_SQLSERVER_SERVER 覆盖服务器。
    const char* live = std::getenv("DBPOOL_SQLSERVER_LIVE");
    if (live == nullptr || std::string(live) != "1")
    {
        std::printf("dbpool sqlserver smoke test passed (live test skipped)\n");
        return 0;
    }

    Sql::SQLServer::Config liveConfig;
    const char* server = std::getenv("DBPOOL_SQLSERVER_SERVER");
    liveConfig.host = (server != nullptr && *server != '\0') ? server : "lpc:localhost";
    liveConfig.port = 0;
    liveConfig.database = "master";
    liveConfig.trustedConnection = true;
    liveConfig.encrypt = false;
    liveConfig.trustServerCertificate = true;
    liveConfig.connectTimeoutSeconds = 5;

    Sql::SQLServer::Connection liveConn(true);
    if (!liveConn.Connect(liveConfig))
    {
        return Fail("live SQL Server Connect() failed");
    }
    if (!liveConn.Ping())
    {
        return Fail("live SQL Server Ping() failed");
    }

    Sql::QueryResult one = liveConn.Query("SELECT 1 AS one;");
    if (!one.ok || one.status != Sql::QueryStatus::Success || one.data.table.columns.size() != 1 ||
        one.data.table.columns[0] != "one" ||
        one.data.table.formats.size() != 1 || one.data.table.formats[0] != Sql::DbType::Int32 ||
        one.data.table.constraints.size() != 1 || one.data.rows.size() != 1 || one.data.rows[0].size() != 1 ||
        !one.data.rows[0][0].has_value() || *one.data.rows[0][0] != "1")
    {
        return Fail("live SELECT 1 failed");
    }

    if (!liveConn.QueryNoReturn("IF OBJECT_ID('tempdb..#dbpool_sqlserver_smoke') IS NOT NULL "
                                "DROP TABLE #dbpool_sqlserver_smoke;") ||
        !liveConn.QueryNoReturn("CREATE TABLE #dbpool_sqlserver_smoke (id INT, name NVARCHAR(20)); "
                                "INSERT INTO #dbpool_sqlserver_smoke VALUES (1, N'alice'), (2, N'bob');"))
    {
        return Fail("live temp table setup failed");
    }

    Sql::QueryResult rows =
        liveConn.Query("SELECT id, name, CAST(NULL AS INT) AS score FROM #dbpool_sqlserver_smoke ORDER BY id;");
    if (!rows.ok || rows.status != Sql::QueryStatus::Success || rows.data.table.columns.size() != 3 ||
        rows.data.table.formats.size() != 3 ||
        rows.data.table.formats[0] != Sql::DbType::Int32 || rows.data.table.constraints.size() != 3 ||
        rows.data.rows.size() != 2)
    {
        return Fail("live result set shape unexpected");
    }
    if (!rows.data.rows[0][1].has_value() || *rows.data.rows[0][1] != "alice" ||
        rows.data.rows[0][2].has_value())
    {
        return Fail("live first row unexpected");
    }
    if (!rows.data.rows[1][1].has_value() || *rows.data.rows[1][1] != "bob")
    {
        return Fail("live second row unexpected");
    }

    liveConn.DisConnect();
    std::printf("dbpool sqlserver smoke test passed (live)\n");
    return 0;
}
