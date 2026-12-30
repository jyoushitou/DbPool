/// @file        sqlite_smoke.cpp
/// @brief       SQLite 单连接冒烟测试：临时文件数据库的打开/建表/插入/查询/关闭/重连
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "SQLite_Connection.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

namespace
{
    int Fail(const char* what)
    {
        std::printf("dbpool sqlite smoke test FAILED: %s\n", what);
        return 1;
    }

    bool HasStatus(const Sql::QueryResult& result, Sql::QueryStatus status)
    {
        return result.status == status && result.ok == (status == Sql::QueryStatus::Success);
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

        void Close() noexcept override
        {
            connection_.Close();
        }

    protected:
        bool QueryNoReturnImpl(const std::string& sql) override
        {
            return connection_.QueryNoReturn(sql);
        }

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

    if (!Sql::Connection::ValidateDDLFragment("id INTEGER PRIMARY KEY") ||
        !Sql::Connection::ValidateDDLFragment("name TEXT DEFAULT 'a;b'") ||
        !Sql::Connection::ValidateDDLFragment("name TEXT DEFAULT '-- /* */'") ||
        !Sql::Connection::ValidateDDLFragment("payload TEXT DEFAULT $$a;b$$") ||
        Sql::Connection::ValidateDDLFragment("") ||
        !Sql::Connection::ValidateDDLFragment("", true) ||
        Sql::Connection::ValidateDDLFragment("id INTEGER; DROP TABLE users") ||
        Sql::Connection::ValidateDDLFragment("id INTEGER -- comment") ||
        Sql::Connection::ValidateDDLFragment("id INTEGER /* comment */") ||
        Sql::Connection::ValidateDDLFragment("id INTEGER (") ||
        Sql::Connection::ValidateDDLFragment("id INTEGER 'unterminated"))
    {
        return Fail("ValidateDDLFragment() returned unexpected result");
    }
    if (!Sql::Connection::ValidateSelectSql("SELECT * FROM users") ||
        !Sql::Connection::ValidateSelectSql("  WITH x AS (SELECT 1) SELECT * FROM x") ||
        !Sql::Connection::ValidateSelectSql("SELECT '--x;' AS value") ||
        Sql::Connection::ValidateSelectSql("UPDATE users SET name = 'x'") ||
        Sql::Connection::ValidateSelectSql("DELETE FROM users") ||
        Sql::Connection::ValidateSelectSql("SELECT 1; DROP TABLE users") ||
        Sql::Connection::ValidateSelectSql("SELECT 1 -- tail") ||
        Sql::Connection::ValidateSelectSql(""))
    {
        return Fail("ValidateSelectSql() returned unexpected result");
    }
    if (!Sql::Connection::ValidateDDLStatement("DROP TABLE users;") ||
        !Sql::Connection::ValidateDDLStatement("CREATE TABLE users (id INTEGER)") ||
        !Sql::Connection::ValidateDDLStatement("CREATE TABLE users (id INTEGER);   ") ||
        Sql::Connection::ValidateDDLStatement("DROP TABLE users; DROP TABLE other;") ||
        Sql::Connection::ValidateDDLStatement("DROP TABLE users; -- comment") ||
        Sql::Connection::ValidateDDLStatement(";") ||
        Sql::Connection::ValidateDDLStatement(""))
    {
        return Fail("ValidateDDLStatement() returned unexpected result");
    }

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
    if (conn.Create("users", "id INTEGER; DROP TABLE users") != Sql::DbResult::InvalidParam ||
        conn.Alter("users", "ADD COLUMN tmp INTEGER -- comment") != Sql::DbResult::InvalidParam ||
        conn.ExecuteDDL("DROP TABLE users; DROP TABLE other;") != Sql::DbResult::InvalidParam)
    {
        return Fail("DDL methods did not reject unsafe SQL fragments");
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
    if (!HasStatus(result, Sql::QueryStatus::Success))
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
    if (!conn.GetTableStructures().empty())
    {
        return Fail("newly created table should not be cached before RefreshTableStructures()");
    }
    if (conn.Insert("users", {{"name", std::nullopt}}) != Sql::DbResult::InvalidParam)
    {
        return Fail("Insert() accepted NULL for a NOT NULL column");
    }
    const auto lazyIt = conn.GetTableStructures().find("users");
    if (lazyIt == conn.GetTableStructures().end() || lazyIt->second.columns != structure.columns)
    {
        return Fail("DML validation did not load a missing table structure");
    }
    if (conn.Insert("users", {{"id", "not-an-int"}, {"name", "dave"}}) != Sql::DbResult::InvalidParam ||
        conn.Insert("users", {{"missing_column", "x"}}) != Sql::DbResult::InvalidParam ||
        conn.Update("users", {{"name", std::nullopt}}, {{"id", Sql::DbCompareOp::Equal, "1"}}) !=
            Sql::DbResult::InvalidParam ||
        conn.Update("users", {{"missing_column", "x"}}, {{"id", Sql::DbCompareOp::Equal, "1"}}) !=
            Sql::DbResult::InvalidParam ||
        conn.Update("users", {{"name", "dave"}}, {{"score", Sql::DbCompareOp::Equal, "not-an-int"}}) !=
            Sql::DbResult::InvalidParam ||
        conn.DeleteWhere("users", {{"missing_column", Sql::DbCompareOp::Equal, "x"}}) !=
            Sql::DbResult::InvalidParam)
    {
        return Fail("DML table validation accepted invalid columns or values");
    }
    if (conn.DeleteWhere("users", {{"id", Sql::DbCompareOp::Equal, "1"},
                                   {"score", Sql::DbCompareOp::Equal, std::nullopt}}) != Sql::DbResult::Success ||
        conn.Changes() != 0)
    {
        return Fail("DML condition validation rejected NULL used for IS NULL");
    }
    if (!conn.RefreshTableStructures())
    {
        return Fail("RefreshTableStructures() failed");
    }
    const Sql::QueryTableMap& tableStructures = conn.GetTableStructures();
    const auto usersIt = tableStructures.find("users");
    if (tableStructures.size() != 1 || usersIt == tableStructures.end() || usersIt->second.name != "users" ||
        usersIt->second.columns != structure.columns || usersIt->second.formats != structure.formats ||
        usersIt->second.constraints.size() != 3)
    {
        return Fail("RefreshTableStructures() returned unexpected table structures");
    }

    Sql::QueryTable externalTable;
    externalTable.name = "ignored";
    externalTable.columns.push_back("name");
    externalTable.formats.push_back(Sql::DbType::String);
    Sql::QueryColumnConstraint externalConstraint;
    externalConstraint.maxLength = 3;
    externalTable.constraints.push_back(externalConstraint);
    Sql::QueryTableMap externalStructures;
    externalStructures.emplace("external_users", std::move(externalTable));
    conn.SetTableStructures(externalStructures);
    const auto externalIt = conn.GetTableStructures().find("external_users");
    if (conn.GetTableStructures().size() != 1 || conn.GetTableStructures().count("users") != 0 ||
        externalIt == conn.GetTableStructures().end() || externalIt->second.name != "external_users" ||
        externalIt->second.columns.size() != 1 || externalIt->second.columns[0] != "name")
    {
        return Fail("SetTableStructures() did not replace the cache");
    }
    if (conn.Insert("external_users", {{"name", "toolong"}}) != Sql::DbResult::InvalidParam)
    {
        return Fail("DML validation did not apply injected column constraints");
    }
    if (!conn.RefreshTableStructures())
    {
        return Fail("RefreshTableStructures() did not restore the cache");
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
    if (baseConnection.AsShared<Sql::SQLite::Connection>())
    {
        return Fail("AsShared() should reject a connection not owned by shared_ptr");
    }
    std::shared_ptr<InterfaceProbe> sharedProbe = std::make_shared<InterfaceProbe>(conn);
    std::shared_ptr<InterfaceProbe> sharedProbeAgain = sharedProbe->AsShared<InterfaceProbe>();
    if (!sharedProbeAgain || sharedProbeAgain.get() != sharedProbe.get() || sharedProbeAgain.use_count() != 2)
    {
        return Fail("AsShared() did not share ownership while downcasting");
    }
    if (sharedProbe->AsShared<Sql::SQLite::Connection>())
    {
        return Fail("AsShared() converted to an unrelated derived type");
    }

    Sql::QueryResult selected = baseConnection.Select("id, name", "users");
    if (!HasStatus(selected, Sql::QueryStatus::Success) || selected.data.table.columns.size() != 2 ||
        selected.data.rows.size() != 3)
    {
        return Fail("generic Select() failed");
    }

    Sql::QueryResult vectorSelected = baseConnection.Select(std::vector<std::string>{"id", "name"}, "users");
    if (!HasStatus(vectorSelected, Sql::QueryStatus::Success) || vectorSelected.data.table.columns.size() != 2 ||
        vectorSelected.data.rows.size() != 3)
    {
        return Fail("safe Select() with column vector failed");
    }
    Sql::QueryResult safeSelected = baseConnection.SelectSafe("id, name", "users");
    if (!HasStatus(safeSelected, Sql::QueryStatus::Success) || safeSelected.data.table.columns.size() != 2 ||
        safeSelected.data.rows.size() != 3)
    {
        return Fail("SelectSafe() failed");
    }
    Sql::QueryResult unsafeSelected =
        baseConnection.SelectSafe("id", "users join users as u on users.id = u.id");
    if (!HasStatus(unsafeSelected, Sql::QueryStatus::InvalidParam) || unsafeSelected.error.empty())
    {
        return Fail("SelectSafe() accepted a JOIN expression");
    }
    Sql::QueryResult invalidVectorColumn = baseConnection.Select(std::vector<std::string>{"id; DROP TABLE users"}, "users");
    if (!HasStatus(invalidVectorColumn, Sql::QueryStatus::InvalidParam) || invalidVectorColumn.error.empty())
    {
        return Fail("safe Select() accepted an invalid column identifier");
    }

    const std::vector<Sql::DbCondition> conditions{{"name", Sql::DbCompareOp::Equal, "bob"}};
    Sql::QueryResult filtered = baseConnection.SelectWhere("id, name", "users", conditions);
    if (!HasStatus(filtered, Sql::QueryStatus::Success) || filtered.data.table.columns.size() != 2 ||
        filtered.data.rows.size() != 1 ||
        filtered.data.rows[0].size() != 2 || !filtered.data.rows[0][1].has_value() ||
        *filtered.data.rows[0][1] != "bob")
    {
        return Fail("generic SelectWhere() with conditions failed");
    }

    Sql::QueryResult rawFiltered = baseConnection.SelectWhere("id", "users", "id = 1");
    if (!HasStatus(rawFiltered, Sql::QueryStatus::Success) || rawFiltered.data.rows.size() != 1 ||
        !rawFiltered.data.rows[0][0].has_value() ||
        *rawFiltered.data.rows[0][0] != "1")
    {
        return Fail("generic SelectWhere() with raw condition failed");
    }

    Sql::QueryResult likeResult = baseConnection.SelectLike("id, name", "users", "name", "'a%'");
    if (!HasStatus(likeResult, Sql::QueryStatus::Success) || likeResult.data.rows.size() != 1 ||
        !likeResult.data.rows[0][1].has_value() ||
        *likeResult.data.rows[0][1] != "alice")
    {
        return Fail("generic SelectLike() failed");
    }

    Sql::QueryResult safeLike = baseConnection.SelectLike(
        "id, name", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Like, "a%"});
    if (!HasStatus(safeLike, Sql::QueryStatus::Success) || safeLike.data.rows.size() != 1 ||
        !safeLike.data.rows[0][1].has_value() ||
        *safeLike.data.rows[0][1] != "alice")
    {
        return Fail("safe SelectLike() failed");
    }
    Sql::QueryResult wrongLikeOp = baseConnection.SelectLike(
        "id", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Equal, "alice"});
    if (!HasStatus(wrongLikeOp, Sql::QueryStatus::InvalidParam) || wrongLikeOp.error.empty())
    {
        return Fail("SelectLike() accepted a non-LIKE condition");
    }
    Sql::QueryResult quotedLike = baseConnection.SelectLike(
        "id", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Like, "%' OR '1'='1"});
    if (!HasStatus(quotedLike, Sql::QueryStatus::Success) || !quotedLike.data.rows.empty())
    {
        return Fail("safe SelectLike() pattern was not escaped");
    }

    Sql::QueryResult pagedRaw = baseConnection.Select("id", "users", Sql::QueryPage{2, 2});
    if (!HasStatus(pagedRaw, Sql::QueryStatus::Success) || pagedRaw.data.rows.size() != 1)
    {
        return Fail("Select() pagination failed");
    }
    Sql::QueryResult pagedSafe = baseConnection.SelectSafe("id, name", "users", Sql::QueryPage{1, 2});
    if (!HasStatus(pagedSafe, Sql::QueryStatus::Success) || pagedSafe.data.rows.size() != 2)
    {
        return Fail("SelectSafe() pagination failed");
    }
    Sql::QueryResult pagedVector =
        baseConnection.Select(std::vector<std::string>{"id"}, "users", Sql::QueryPage{1, 2});
    if (!HasStatus(pagedVector, Sql::QueryStatus::Success) || pagedVector.data.rows.size() != 2)
    {
        return Fail("safe Select() pagination failed");
    }
    Sql::QueryResult pagedWhere =
        baseConnection.SelectWhere("id, name", "users", conditions, Sql::QueryPage{1, 1});
    if (!HasStatus(pagedWhere, Sql::QueryStatus::Success) || pagedWhere.data.rows.size() != 1)
    {
        return Fail("SelectWhere() pagination failed");
    }
    Sql::QueryResult invalidPage = baseConnection.SelectSafe("id", "users", Sql::QueryPage{0, 2});
    if (!HasStatus(invalidPage, Sql::QueryStatus::InvalidParam) || invalidPage.error.empty())
    {
        return Fail("SelectSafe() accepted page 0");
    }

    conn.SetForcePaginationEnabled(true);
    if (!conn.IsForcePaginationEnabled())
    {
        return Fail("SetForcePaginationEnabled() failed");
    }
    Sql::QueryResult missingPageRaw = baseConnection.Select("id", "users");
    Sql::QueryResult missingPageSafe = baseConnection.SelectSafe("id, name", "users");
    Sql::QueryResult missingPageVector = baseConnection.Select(std::vector<std::string>{"id"}, "users");
    Sql::QueryResult missingPageWhere = baseConnection.SelectWhere("id", "users", conditions);
    Sql::QueryResult missingPageLike = baseConnection.SelectLike(
        "id", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Like, "a%"});
    Sql::QueryResult missingPageRawWhere = baseConnection.SelectWhere("id", "users", "id = 1");
    Sql::QueryResult missingPageRawLike = baseConnection.SelectLike("id", "users", "name", "'a%'");
    if (missingPageRaw.ok || missingPageRaw.error.find("分页") == std::string::npos ||
        missingPageSafe.ok || missingPageSafe.error.find("分页") == std::string::npos ||
        missingPageVector.ok || missingPageVector.error.find("分页") == std::string::npos ||
        missingPageWhere.ok || missingPageWhere.error.find("分页") == std::string::npos ||
        missingPageLike.ok || missingPageLike.error.find("分页") == std::string::npos ||
        missingPageRawWhere.ok || missingPageRawWhere.error.find("分页") == std::string::npos ||
        missingPageRawLike.ok || missingPageRawLike.error.find("分页") == std::string::npos)
    {
        return Fail("forced pagination did not reject queries without page parameters");
    }
    if (missingPageRaw.status != Sql::QueryStatus::InvalidParam ||
        missingPageSafe.status != Sql::QueryStatus::InvalidParam ||
        missingPageVector.status != Sql::QueryStatus::InvalidParam ||
        missingPageWhere.status != Sql::QueryStatus::InvalidParam ||
        missingPageLike.status != Sql::QueryStatus::InvalidParam ||
        missingPageRawWhere.status != Sql::QueryStatus::InvalidParam ||
        missingPageRawLike.status != Sql::QueryStatus::InvalidParam)
    {
        return Fail("forced pagination rejection should report InvalidParam");
    }
    Sql::QueryResult pagedWhenForced = baseConnection.SelectSafe("id, name", "users", Sql::QueryPage{1, 2});
    if (!HasStatus(pagedWhenForced, Sql::QueryStatus::Success) || pagedWhenForced.data.rows.size() != 2)
    {
        return Fail("pagination failed while forced pagination was enabled");
    }
    conn.SetForcePaginationEnabled(false);
    if (conn.IsForcePaginationEnabled())
    {
        return Fail("SetForcePaginationEnabled(false) failed");
    }

    conn.SetRawQueryEnabled(false);
    Sql::QueryResult blockedSelect = baseConnection.Select("id", "users");
    Sql::QueryResult blockedWhere = baseConnection.SelectWhere("id", "users", "id = 1");
    Sql::QueryResult blockedLike = baseConnection.SelectLike("id", "users", "name", "'a%'");
    if (!HasStatus(blockedSelect, Sql::QueryStatus::Disabled) || blockedSelect.error.empty() ||
        !HasStatus(blockedWhere, Sql::QueryStatus::Disabled) || blockedWhere.error.empty() ||
        !HasStatus(blockedLike, Sql::QueryStatus::Disabled) || blockedLike.error.empty())
    {
        return Fail("raw Select helpers should respect the raw query switch");
    }
    Sql::QueryResult safeWhileDisabled = baseConnection.SelectWhere("id, name", "users", conditions);
    if (!HasStatus(safeWhileDisabled, Sql::QueryStatus::Success) || safeWhileDisabled.data.rows.size() != 1)
    {
        return Fail("safe SelectWhere() should work while raw query is disabled");
    }
    Sql::QueryResult safeSelectWhileDisabled = baseConnection.SelectSafe("id, name", "users");
    if (!HasStatus(safeSelectWhileDisabled, Sql::QueryStatus::Success) ||
        safeSelectWhileDisabled.data.rows.size() != 3)
    {
        return Fail("SelectSafe() should work while raw query is disabled");
    }
    Sql::QueryResult vectorSelectWhileDisabled =
        baseConnection.Select(std::vector<std::string>{"id", "name"}, "users");
    if (!HasStatus(vectorSelectWhileDisabled, Sql::QueryStatus::Success) ||
        vectorSelectWhileDisabled.data.rows.size() != 3)
    {
        return Fail("safe Select(vector) should work while raw query is disabled");
    }
    Sql::QueryResult safeLikeWhileDisabled = baseConnection.SelectLike(
        "id, name", "users", Sql::DbCondition{"name", Sql::DbCompareOp::Like, "a%"});
    if (!HasStatus(safeLikeWhileDisabled, Sql::QueryStatus::Success) ||
        safeLikeWhileDisabled.data.rows.size() != 1 ||
        !safeLikeWhileDisabled.data.rows[0][1].has_value() ||
        *safeLikeWhileDisabled.data.rows[0][1] != "alice")
    {
        return Fail("safe SelectLike() should work while raw query is disabled");
    }
    conn.SetRawQueryEnabled(true);

    Sql::QueryResult empty = conn.Query("SELECT id, name FROM users WHERE id < 0;");
    if (!HasStatus(empty, Sql::QueryStatus::Success) || empty.data.table.columns.size() != 2 ||
        empty.data.table.columns[0] != "id" ||
        empty.data.table.columns[1] != "name" || empty.data.table.formats.size() != 2 ||
        empty.data.table.formats[0] != Sql::DbType::Int32 || empty.data.table.formats[1] != Sql::DbType::String ||
        empty.data.table.constraints.size() != 2 || !empty.data.table.constraints[0].primaryKey || !empty.data.rows.empty())
    {
        return Fail("empty result set did not keep the column metadata or had unexpected rows");
    }

    Sql::QueryResult noResult = conn.Query("UPDATE users SET score = score WHERE id < 0;");
    if (!HasStatus(noResult, Sql::QueryStatus::Success) || !noResult.data.table.columns.empty() ||
        !noResult.data.table.formats.empty() ||
        !noResult.data.table.constraints.empty() || !noResult.data.rows.empty())
    {
        return Fail("statement without result set should have empty table metadata and rows");
    }

    Sql::QueryResult sqlFailure = conn.Query("SELECT * FROM missing_table;");
    if (!HasStatus(sqlFailure, Sql::QueryStatus::Failed) || sqlFailure.error.empty())
    {
        return Fail("SQL execution failure should report Failed");
    }

    if (conn.Create("ddl_options_t", "id INTEGER PRIMARY KEY, name TEXT NOT NULL",
                    "WITHOUT ROWID; DROP TABLE users") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("ddl_copy_t", "DELETE FROM users") != Sql::DbResult::InvalidParam ||
        conn.CreateAs("bad;table", "SELECT 1") != Sql::DbResult::InvalidParam)
    {
        return Fail("SQLite DDL extensions accepted invalid parameters");
    }
    if (conn.Create("ddl_options_t", "id INTEGER PRIMARY KEY, name TEXT NOT NULL",
                    "STRICT, WITHOUT ROWID") != Sql::DbResult::Success)
    {
        return Fail("SQLite Create() with table options failed");
    }
    if (conn.CreateAs("ddl_copy_t", "SELECT id, name FROM users") != Sql::DbResult::Success)
    {
        return Fail("SQLite CreateAs() failed");
    }
    Sql::QueryResult copiedCount = conn.Query("SELECT COUNT(*) FROM ddl_copy_t;");
    if (!HasStatus(copiedCount, Sql::QueryStatus::Success) || copiedCount.data.rows.size() != 1 ||
        !copiedCount.data.rows[0][0].has_value() || *copiedCount.data.rows[0][0] != "3")
    {
        return Fail("SQLite CreateAs() did not copy query rows");
    }
    if (conn.Drop("ddl_copy_t") != Sql::DbResult::Success ||
        conn.Drop("ddl_options_t") != Sql::DbResult::Success || conn.GetTableStructures().size() != 1 ||
        conn.GetTableStructures().count("users") != 1)
    {
        return Fail("SQLite DDL extensions did not refresh table structures");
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
    Sql::QueryResult disconnected = conn.Query("SELECT 1;");
    if (!HasStatus(disconnected, Sql::QueryStatus::NotConnected) || disconnected.error.empty())
    {
        return Fail("query after DisConnect() should report NotConnected");
    }

    if (!conn.Connect(config))
    {
        return Fail("reconnect failed");
    }
    const auto reconnectedIt = conn.GetTableStructures().find("users");
    if (conn.GetTableStructures().size() != 1 || reconnectedIt == conn.GetTableStructures().end() ||
        reconnectedIt->second.name != "users" || reconnectedIt->second.columns.size() != 3)
    {
        return Fail("Connect() did not load table structures");
    }
    Sql::QueryResult count = conn.Query("SELECT COUNT(*) FROM users;");
    if (!HasStatus(count, Sql::QueryStatus::Success) || count.data.table.formats.size() != 1 ||
        count.data.table.formats[0] != Sql::DbType::Int32 ||
        count.data.rows.size() != 1 || !count.data.rows[0][0].has_value() || *count.data.rows[0][0] != "3")
    {
        return Fail("query after reconnect failed");
    }
    if (conn.Drop("users") != Sql::DbResult::Success || !conn.GetTableStructures().empty())
    {
        return Fail("Drop() did not refresh cached table structures");
    }
    conn.Close();
    if (conn.IsConnected() || conn.Ping() || !conn.GetTableStructures().empty())
    {
        return Fail("Close() did not disconnect the SQLite connection");
    }
    conn.Close();

    fs::remove(dbPath, ec);
    std::printf("dbpool sqlite smoke test passed\n");
    return 0;
}
