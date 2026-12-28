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

    class InterfaceProbe : public Sql::Connection
    {
    public:
        explicit InterfaceProbe(Sql::SQLite::Connection& connection)
            : Sql::Connection(true), connection_(connection)
        {
        }

        using Sql::Connection::QueryTableStructure;
        using Sql::Connection::ValidateValue;

        bool Ping() override
        {
            return connection_.Ping();
        }

        bool QueryNoReturn(const std::string& sql) override
        {
            return connection_.QueryNoReturn(sql);
        }

    protected:
        bool QuoteValue(const Sql::DbValue& value, std::string& out) const override
        {
            if (!value.has_value())
            {
                out = "NULL";
                return true;
            }
            out = "'";
            for (char c : *value)
            {
                out += c;
                if (c == '\'')
                {
                    out += '\'';
                }
            }
            out += "'";
            return true;
        }

        Sql::QueryResult QueryImpl(const std::string& sql) override
        {
            return connection_.Query(sql);
        }

        bool QueryTableNames(std::vector<std::string>& names) override
        {
            names.clear();
            return true;
        }

    private:
        Sql::SQLite::Connection& connection_;
    };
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
    if (!conn.GetTableStructures().empty())
    {
        return Fail("new empty database should not contain table structures");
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

    InterfaceProbe probe(conn);
    const Sql::QueryTable structure = probe.QueryTableStructure("users");
    if (structure.name != "users" || structure.columns != result.data.table.columns ||
        structure.formats != result.data.table.formats)
    {
        return Fail("QueryTableStructure() returned unexpected columns or data formats");
    }
    if (structure.constraints.size() != 3 || !structure.constraints[0].primaryKey ||
        !structure.constraints[0].autoIncrement || structure.constraints[1].nullable ||
        !structure.constraints[2].nullable)
    {
        return Fail("QueryTableStructure() returned unexpected column constraints");
    }
    if (!probe.QueryTableStructure("bad;table").columns.empty())
    {
        return Fail("QueryTableStructure() accepted an invalid identifier");
    }
    if (!conn.RefreshTableStructures() || conn.GetTableStructures().size() != 1 ||
        conn.GetTableStructures()[0].name != "users" ||
        conn.GetTableStructures()[0].columns != structure.columns ||
        conn.GetTableStructures()[0].formats != structure.formats ||
        conn.GetTableStructures()[0].constraints.size() != 3)
    {
        return Fail("RefreshTableStructures() returned unexpected table structures");
    }

    std::string validationError;
    if (probe.ValidateValue(Sql::DbValue{}, structure.formats[1], structure.constraints[1], &validationError) ||
        validationError.empty())
    {
        return Fail("ValidateValue() accepted NULL for a NOT NULL column");
    }
    if (!probe.ValidateValue(Sql::DbValue{}, structure.formats[2], structure.constraints[2]))
    {
        return Fail("ValidateValue() rejected NULL for a nullable column");
    }

    Sql::QueryColumnConstraint intConstraint;
    if (!probe.ValidateValue(Sql::DbValue("2147483647"), Sql::DbType::Int32, intConstraint) ||
        probe.ValidateValue(Sql::DbValue("2147483648"), Sql::DbType::Int32, intConstraint))
    {
        return Fail("ValidateValue() integer range check failed");
    }

    Sql::QueryColumnConstraint unsignedConstraint;
    unsignedConstraint.unsignedType = true;
    if (!probe.ValidateValue(Sql::DbValue("4294967295"), Sql::DbType::Int32, unsignedConstraint) ||
        probe.ValidateValue(Sql::DbValue("-1"), Sql::DbType::Int32, unsignedConstraint))
    {
        return Fail("ValidateValue() unsigned integer check failed");
    }

    Sql::QueryColumnConstraint lengthConstraint;
    lengthConstraint.maxLength = 3;
    if (!probe.ValidateValue(Sql::DbValue("abc"), Sql::DbType::String, lengthConstraint) ||
        probe.ValidateValue(Sql::DbValue("abcd"), Sql::DbType::String, lengthConstraint))
    {
        return Fail("ValidateValue() string length check failed");
    }

    Sql::QueryColumnConstraint decimalConstraint;
    decimalConstraint.decimals = 2;
    if (!probe.ValidateValue(Sql::DbValue("12.34"), Sql::DbType::Decimal, decimalConstraint) ||
        probe.ValidateValue(Sql::DbValue("12.345"), Sql::DbType::Decimal, decimalConstraint))
    {
        return Fail("ValidateValue() decimal check failed");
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

    Sql::Connection& baseConnection = conn;
    Sql::QueryResult selected = baseConnection.Select("id, name", "users");
    if (!selected.ok || selected.data.table.columns.size() != 2 || selected.data.rows.size() != 3)
    {
        return Fail("generic Select() failed");
    }

    const std::vector<Sql::DbCondition> conditions{{"name", Sql::DbCompareOp::Equal, "bob"}};
    Sql::QueryResult filtered = baseConnection.SelectWhere("id, name", "users", conditions);
    if (!filtered.ok || filtered.data.table.columns.size() != 2 || filtered.data.rows.size() != 1 ||
        filtered.data.rows[0].size() != 2 || !filtered.data.rows[0][1].has_value() ||
        *filtered.data.rows[0][1] != "bob")
    {
        return Fail("generic SelectWhere() with conditions failed");
    }

    Sql::QueryResult rawFiltered = baseConnection.SelectWhere("id", "users", "id = 1");
    if (!rawFiltered.ok || rawFiltered.data.rows.size() != 1 || !rawFiltered.data.rows[0][0].has_value() ||
        *rawFiltered.data.rows[0][0] != "1")
    {
        return Fail("generic SelectWhere() with raw condition failed");
    }

    Sql::QueryResult likeResult = baseConnection.SelectLike("id, name", "users", "name", "'a%'");
    if (!likeResult.ok || likeResult.data.rows.size() != 1 || !likeResult.data.rows[0][1].has_value() ||
        *likeResult.data.rows[0][1] != "alice")
    {
        return Fail("generic SelectLike() failed");
    }

    Sql::QueryResult safeLike = baseConnection.SelectLike(
        "id, name", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Like, "a%"});
    if (!safeLike.ok || safeLike.data.rows.size() != 1 || !safeLike.data.rows[0][1].has_value() ||
        *safeLike.data.rows[0][1] != "alice")
    {
        return Fail("safe SelectLike() failed");
    }
    Sql::QueryResult wrongLikeOp = baseConnection.SelectLike(
        "id", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Equal, "alice"});
    if (wrongLikeOp.ok || wrongLikeOp.error.empty())
    {
        return Fail("SelectLike() accepted a non-LIKE condition");
    }
    Sql::QueryResult quotedLike = baseConnection.SelectLike(
        "id", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Like, "%' OR '1'='1"});
    if (!quotedLike.ok || !quotedLike.data.rows.empty())
    {
        return Fail("safe SelectLike() pattern was not escaped");
    }

    conn.SetRawQueryEnabled(false);
    Sql::QueryResult blockedSelect = baseConnection.Select("id", "users");
    Sql::QueryResult blockedWhere = baseConnection.SelectWhere("id", "users", "id = 1");
    Sql::QueryResult blockedLike = baseConnection.SelectLike("id", "users", "name", "'a%'");
    if (blockedSelect.ok || blockedSelect.error.empty() || blockedWhere.ok || blockedWhere.error.empty() ||
        blockedLike.ok || blockedLike.error.empty())
    {
        return Fail("raw Select helpers should respect the raw query switch");
    }
    Sql::QueryResult safeWhileDisabled = baseConnection.SelectWhere("id, name", "users", conditions);
    if (!safeWhileDisabled.ok || safeWhileDisabled.data.rows.size() != 1)
    {
        return Fail("safe SelectWhere() should work while raw query is disabled");
    }
    Sql::QueryResult safeLikeWhileDisabled = baseConnection.SelectLike(
        "id, name", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Like, "a%"});
    if (!safeLikeWhileDisabled.ok || safeLikeWhileDisabled.data.rows.size() != 1 ||
        !safeLikeWhileDisabled.data.rows[0][1].has_value() ||
        *safeLikeWhileDisabled.data.rows[0][1] != "alice")
    {
        return Fail("safe SelectLike() should work while raw query is disabled");
    }
    conn.SetRawQueryEnabled(true);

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
    if (!conn.GetTableStructures().empty())
    {
        return Fail("DisConnect() did not clear cached table structures");
    }

    if (!conn.Connect(config))
    {
        return Fail("reconnect failed");
    }
    if (conn.GetTableStructures().size() != 1 || conn.GetTableStructures()[0].name != "users" ||
        conn.GetTableStructures()[0].columns.size() != 3)
    {
        return Fail("Connect() did not load table structures");
    }
    Sql::QueryResult count = conn.Query("SELECT COUNT(*) FROM users;");
    if (!count.ok || count.data.table.formats.size() != 1 || count.data.table.formats[0] != Sql::DbType::Int32 ||
        count.data.rows.size() != 1 || !count.data.rows[0][0].has_value() || *count.data.rows[0][0] != "3")
    {
        return Fail("query after reconnect failed");
    }
    if (conn.Drop("users") != Sql::DbResult::Success || !conn.GetTableStructures().empty())
    {
        return Fail("Drop() did not refresh cached table structures");
    }
    conn.DisConnect();

    fs::remove(dbPath, ec);
    std::printf("dbpool sqlite smoke test passed\n");
    return 0;
}
