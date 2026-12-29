/// @file        smoke.cpp
/// @brief       冒烟测试：MySQL 适配组件 + 通用连接池（不连库）
/// @author      jyoushitou
/// @date        2026-10-24
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "MySQL_Connection.h"

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

/// @brief       测试内部实现
namespace
{
    /// @brief      打印失败原因并返回失败码
    /// @param[in]  what 失败项说明
    /// @return     固定返回 1
    int Fail(const char* what)
    {
        std::printf("dbpool smoke test FAILED: %s\n", what);
        return 1;
    }

    /// @brief 捕获 MySQL 专属 DDL 方法生成的 SQL
    class DdlCaptureConnection : public Sql::MySQL::Connection
    {
    public:
        DdlCaptureConnection() : Sql::MySQL::Connection(true)
        {
        }

        Sql::DbResult ExecuteDDL(const std::string& sql) override
        {
            lastSql = sql;
            return Sql::DbResult::Success;
        }

        std::string lastSql;
    };
} // namespace

int main()
{
    Sql::MySQL::Config config;
    if (config.host != "127.0.0.1" || config.port != 3306 || config.user != "root" ||
        !config.password.empty() || !config.database.empty() || config.connectTimeoutSeconds != 5)
    {
        return Fail("unexpected default MySQL Config");
    }
    // MySQL 专属 DDL 扩展生成的 SQL
    {
        DdlCaptureConnection ddlCapture;
        if (ddlCapture.Create("users", "id BIGINT PRIMARY KEY, name VARCHAR(64)",
                              "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4") != Sql::DbResult::Success ||
            ddlCapture.lastSql !=
                "create table users (id BIGINT PRIMARY KEY, name VARCHAR(64)) "
                "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;")
        {
            return Fail("Create() with MySQL table options generated unexpected SQL");
        }
        if (ddlCapture.CreateAs("users_copy", "SELECT * FROM users",
                                "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4") != Sql::DbResult::Success ||
            ddlCapture.lastSql !=
                "create table users_copy ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 as SELECT * FROM users;")
        {
            return Fail("CreateAs() generated unexpected SQL");
        }
        if (ddlCapture.CreateAs("users_copy", "SELECT * FROM users") != Sql::DbResult::Success ||
            ddlCapture.lastSql != "create table users_copy as SELECT * FROM users;")
        {
            return Fail("CreateAs() without table options generated unexpected SQL");
        }
        if (ddlCapture.Create("users", "id INT", "") != Sql::DbResult::Success ||
            ddlCapture.lastSql != "create table users (id INT);")
        {
            return Fail("Create() without table options generated unexpected SQL");
        }
        if (ddlCapture.Create("bad;table", "id INT", "ENGINE=InnoDB") != Sql::DbResult::InvalidParam ||
            ddlCapture.CreateAs("copy", "", "") != Sql::DbResult::InvalidParam ||
            ddlCapture.CreateAs("copy", "SELECT 1", std::string("ENGINE=InnoDB") + '\0') !=
                Sql::DbResult::InvalidParam)
        {
            return Fail("MySQL DDL extensions should reject invalid parameters");
        }
        if (ddlCapture.Create("users", "id INT; DROP TABLE users", "ENGINE=InnoDB") !=
                Sql::DbResult::InvalidParam ||
            ddlCapture.Create("users", "id INT -- comment", "ENGINE=InnoDB") !=
                Sql::DbResult::InvalidParam ||
            ddlCapture.Create("users", "id INT", "ENGINE=InnoDB; DROP TABLE users") !=
                Sql::DbResult::InvalidParam ||
            ddlCapture.CreateAs("copy", "DELETE FROM users", "") != Sql::DbResult::InvalidParam ||
            ddlCapture.CreateAs("copy", "SELECT 1; DROP TABLE users", "") != Sql::DbResult::InvalidParam ||
            ddlCapture.CreateAs("copy", "SELECT 1 -- comment", "") != Sql::DbResult::InvalidParam ||
            ddlCapture.CreateAs("copy", "SELECT 1", "ENGINE=InnoDB -- comment") !=
                Sql::DbResult::InvalidParam)
        {
            return Fail("MySQL DDL extensions should reject unsafe SQL fragments");
        }
    }

    // 1) MySQL 单连接：不连库也能构造/析构，且状态正确
    {
        Sql::MySQL::Connection conn(true);

        if (conn.IsConnected())
        {
            return Fail("new Connection should not be connected");
        }
        if (!conn.GetTempConnect())
        {
            return Fail("TempConnect flag not preserved");
        }
        if (conn.GetIdleSeconds() < 0)
        {
            return Fail("LastUsedTime not initialized");
        }
        if (conn.Ping())
        {
            return Fail("Ping() on closed connection should return false");
        }
        if (conn.Insert("t", {{"v", "x"}}) != Sql::DbResult::NotConnected)
        {
            return Fail("DML on a closed connection should return NotConnected");
        }
        if (conn.Update("t", {{"v", "x"}}, {{"v", Sql::DbCompareOp::Equal, "old"}}) !=
                Sql::DbResult::NotConnected ||
            conn.Delete("t") != Sql::DbResult::NotConnected ||
            conn.DeleteWhere("t", {{"v", Sql::DbCompareOp::Equal, "x"}}) != Sql::DbResult::NotConnected)
        {
            return Fail("all DML interfaces on a closed connection should return NotConnected");
        }
        if (conn.ExecuteDDL("CREATE TABLE t (id INTEGER);") != Sql::DbResult::NotConnected)
        {
            return Fail("DDL on a closed connection should return NotConnected");
        }
        if (conn.Create("t", "id INTEGER") != Sql::DbResult::NotConnected ||
            conn.Alter("t", "ADD COLUMN v INTEGER") != Sql::DbResult::NotConnected ||
            conn.Drop("t") != Sql::DbResult::NotConnected)
        {
            return Fail("DDL interfaces on a closed connection should return NotConnected");
        }
        if (conn.Create("t", "id INTEGER", "ENGINE=InnoDB") != Sql::DbResult::NotConnected ||
            conn.CreateAs("t", "SELECT 1", "ENGINE=InnoDB") != Sql::DbResult::NotConnected)
        {
            return Fail("MySQL DDL extensions on a closed connection should return NotConnected");
        }
        if (conn.Create("bad;table", "id INTEGER") != Sql::DbResult::InvalidParam ||
            conn.Create("t", "") != Sql::DbResult::InvalidParam ||
            conn.Alter("t", "") != Sql::DbResult::InvalidParam ||
            conn.Drop("bad;table") != Sql::DbResult::InvalidParam ||
            conn.ExecuteDDL("") != Sql::DbResult::InvalidParam)
        {
            return Fail("DDL interfaces should reject invalid parameters with InvalidParam");
        }
        if (conn.Create("t", "id INTEGER; DROP TABLE t") != Sql::DbResult::InvalidParam ||
            conn.Alter("t", "ADD COLUMN v INTEGER -- comment") != Sql::DbResult::InvalidParam ||
            conn.ExecuteDDL("DROP TABLE t; DROP TABLE u;") != Sql::DbResult::InvalidParam ||
            conn.ExecuteDDL("DROP TABLE t; -- comment") != Sql::DbResult::InvalidParam)
        {
            return Fail("base DDL interfaces should reject unsafe SQL fragments");
        }
        if (conn.Create("t", "", "ENGINE=InnoDB") != Sql::DbResult::InvalidParam ||
            conn.CreateAs("bad;table", "SELECT 1", "") != Sql::DbResult::InvalidParam ||
            conn.CreateAs("t", "", "ENGINE=InnoDB") != Sql::DbResult::InvalidParam ||
            conn.CreateAs("t", "SELECT 1", std::string("ENGINE=InnoDB") + '\0') !=
                Sql::DbResult::InvalidParam)
        {
            return Fail("MySQL DDL extensions should reject invalid parameters");
        }
        conn.SetDDLEnabled(false);
        if (conn.Create("t", "id INTEGER") != Sql::DbResult::Disabled ||
            conn.Alter("t", "ADD COLUMN v INTEGER") != Sql::DbResult::Disabled ||
            conn.Drop("t") != Sql::DbResult::Disabled ||
            conn.ExecuteDDL("DROP TABLE t;") != Sql::DbResult::Disabled)
        {
            return Fail("DDL interfaces should respect SetDDLEnabled(false)");
        }
        if (conn.Create("t", "id INTEGER", "ENGINE=InnoDB") != Sql::DbResult::Disabled ||
            conn.CreateAs("t", "SELECT 1", "ENGINE=InnoDB") != Sql::DbResult::Disabled)
        {
            return Fail("MySQL DDL extensions should respect SetDDLEnabled(false)");
        }
        conn.SetDDLEnabled(true);
        Sql::QueryResult closedQuery = conn.Query("SELECT 1;");
        if (closedQuery.ok || closedQuery.status != Sql::QueryStatus::NotConnected || closedQuery.error.empty())
        {
            return Fail("Query() on a closed connection should report NotConnected");
        }
        Sql::QueryResult selectResult = conn.Select("1", "t");
        if (selectResult.ok || selectResult.status != Sql::QueryStatus::NotConnected || selectResult.error.empty())
        {
            return Fail("Select() on a closed connection should return a failed QueryResult");
        }
        conn.SetRawQueryEnabled(false);
        Sql::QueryResult blockedSelect = conn.Select("1", "t");
        if (blockedSelect.ok || blockedSelect.status != Sql::QueryStatus::Disabled ||
            blockedSelect.error.find("已禁用") == std::string::npos)
        {
            return Fail("Select() should respect the raw query switch");
        }
        Sql::QueryResult safeWhileRawDisabled = conn.SelectSafe("id", "t");
        if (safeWhileRawDisabled.ok || safeWhileRawDisabled.status != Sql::QueryStatus::NotConnected ||
            safeWhileRawDisabled.error.empty())
        {
            return Fail("SelectSafe() should still work while raw query is disabled");
        }
        conn.SetRawQueryEnabled(true);
        Sql::QueryResult invalidSafeSelect = conn.SelectSafe("1", "t");
        if (invalidSafeSelect.ok || invalidSafeSelect.status != Sql::QueryStatus::InvalidParam ||
            invalidSafeSelect.error.empty())
        {
            return Fail("SelectSafe() should reject an invalid identifier with InvalidParam");
        }
        Sql::QueryResult invalidVectorSelect =
            conn.Select(std::vector<std::string>{"id; DROP TABLE t"}, "t");
        if (invalidVectorSelect.ok || invalidVectorSelect.status != Sql::QueryStatus::InvalidParam ||
            invalidVectorSelect.error.empty())
        {
            return Fail("Select(vector) should reject an invalid identifier with InvalidParam");
        }
        Sql::QueryResult vectorSelect = conn.Select(std::vector<std::string>{"id"}, "t");
        if (vectorSelect.ok || vectorSelect.status != Sql::QueryStatus::NotConnected || vectorSelect.error.empty())
        {
            return Fail("safe Select(vector) on a closed connection should return a failed QueryResult");
        }
        Sql::QueryResult safeSelect = conn.SelectSafe("id", "t");
        if (safeSelect.ok || safeSelect.status != Sql::QueryStatus::NotConnected || safeSelect.error.empty())
        {
            return Fail("SelectSafe() on a closed connection should return a failed QueryResult");
        }
        conn.SetForcePaginationEnabled(true);
        Sql::QueryResult missingPageRaw = conn.Select("id", "t");
        Sql::QueryResult missingPageVector = conn.Select(std::vector<std::string>{"id"}, "t");
        Sql::QueryResult missingPageSafe = conn.SelectSafe("id", "t");
        if (missingPageRaw.status != Sql::QueryStatus::InvalidParam ||
            missingPageRaw.error.find("分页") == std::string::npos ||
            missingPageVector.status != Sql::QueryStatus::InvalidParam ||
            missingPageVector.error.find("分页") == std::string::npos ||
            missingPageSafe.status != Sql::QueryStatus::InvalidParam ||
            missingPageSafe.error.find("分页") == std::string::npos)
        {
            return Fail("MySQL query helpers should enforce forced pagination");
        }
        conn.SetForcePaginationEnabled(false);
    }

    // 2) 通用连接池：未 init 时拒绝等待，shutdown 可安全清理
    Sql::DbPool& pool = Sql::DbPool::Instance();
    if (pool.WaitQueueSize() != 0)
    {
        return Fail("wait queue should start empty");
    }

    const Sql::DbPoolResult accepted = pool.WaitForConnection([](std::shared_ptr<Sql::Connection>) {});
    if (accepted != Sql::DbPoolResult::NotInitialized)
    {
        return Fail("WaitForConnection() should reject an inactive pool");
    }
    if (pool.WaitQueueSize() != 0)
    {
        return Fail("WaitQueueSize() should remain empty for an inactive pool");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() failed on an idle pool");
    }

    std::printf("dbpool smoke test passed\n");
    return 0;
}
