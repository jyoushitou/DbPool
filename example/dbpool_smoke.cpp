/// @file        dbpool_smoke.cpp
/// @brief       DbPool 通用连接池冒烟测试：使用 :memory: SQLite 连接验证池化流程
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "SQLite_Connection.h"

#include <cstdio>
#include <memory>
#include <string>

namespace
{
    int Fail(const char* what)
    {
        std::printf("dbpool smoke test FAILED: %s\n", what);
        return 1;
    }

    bool Succeeded(Sql::DbResult result)
    {
        return result == Sql::DbResult::Success;
    }
} // namespace

int main()
{
    Sql::ConnectionConfig connectionConfig;
    if (connectionConfig.host != "127.0.0.1" || connectionConfig.port != 0)
    {
        return Fail("unexpected ConnectionConfig defaults");
    }
    connectionConfig.host = "127.0.0.1";
    connectionConfig.port = 3306;
    connectionConfig.user = "root";
    connectionConfig.password = "secret";
    if (connectionConfig.host != "127.0.0.1" || connectionConfig.port != 3306 ||
        connectionConfig.user != "root" || connectionConfig.password != "secret")
    {
        return Fail("ConnectionConfig fields were not preserved");
    }

    Sql::DbPoolConfig config;
    config.initSize = 1;
    config.maxSize = 1;
    config.idleTimeoutSeconds = 60;
    config.waitQueueMax = 4;

    Sql::SQLite::Config sqliteConfig;
    sqliteConfig.path = ":memory:";

    Sql::DbPool& pool = Sql::DbPool::Instance();
    if (&pool != &Sql::DbPool::Instance())
    {
        return Fail("DbPool::Instance() returned different instances");
    }
    bool queryHit = true;
    Sql::QueryResult notReady = pool.Query("SELECT 1;", &queryHit);
    if (notReady.ok || notReady.status != Sql::QueryStatus::NotConnected || notReady.error.empty() || queryHit ||
        pool.QueryNoReturn("SELECT 1;"))
    {
        return Fail("DbPool query APIs should fail before init");
    }
    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() failed");
    }

    queryHit = true;
    Sql::QueryResult quick = pool.Query("SELECT 1 AS value;", &queryHit);
    if (!quick.ok || quick.status != Sql::QueryStatus::Success || quick.data.rows.size() != 1 ||
        quick.data.rows[0].size() != 1 || !quick.data.rows[0][0].has_value() ||
        *quick.data.rows[0][0] != "1" || queryHit)
    {
        return Fail("first DbPool::Query() should miss the query cache");
    }
    queryHit = false;
    quick = pool.Query("SELECT 1 AS value;", &queryHit);
    if (!quick.ok || !queryHit)
    {
        return Fail("second DbPool::Query() should hit the query cache");
    }

    std::shared_ptr<Sql::Connection> heldConnection = pool.GetConnection();
    if (!heldConnection)
    {
        return Fail("DbPool::GetConnection() failed while checking query cache");
    }
    bool heldCacheHit = false;
    quick = pool.Query("SELECT 1 AS value;", &heldCacheHit);
    if (!quick.ok || !heldCacheHit)
    {
        return Fail("DbPool::Query() cache hit should not require a connection");
    }
    heldCacheHit = true;
    Sql::QueryResult noConnection = pool.Query("SELECT 2 AS value;", &heldCacheHit);
    if (noConnection.ok || noConnection.status != Sql::QueryStatus::NotConnected || heldCacheHit)
    {
        return Fail("uncached DbPool::Query() should report NotConnected when no connection is available");
    }
    pool.ReConnection(std::move(heldConnection));

    if (!pool.QueryNoReturn("CREATE TABLE quick_query_t (id INTEGER PRIMARY KEY, v TEXT);") ||
        !pool.QueryNoReturn("INSERT INTO quick_query_t (id, v) VALUES (1, 'quick');") ||
        !pool.QueryNoReturn("UPDATE quick_query_t SET v = 'fast' WHERE id = 1;"))
    {
        return Fail("DbPool::QueryNoReturn() failed");
    }
    queryHit = true;
    quick = pool.Query("SELECT 1 AS value;", &queryHit);
    if (!quick.ok || queryHit)
    {
        return Fail("DbPool::QueryNoReturn() did not invalidate the query cache");
    }
    quick = pool.Query("SELECT 1 AS value;", &queryHit);
    if (!quick.ok || !queryHit)
    {
        return Fail("SELECT result was not cached after QueryNoReturn()");
    }

    queryHit = true;
    quick = pool.Query("SELECT v FROM quick_query_t WHERE id = 1;", &queryHit);
    if (!quick.ok || quick.data.rows.size() != 1 || quick.data.rows[0].size() != 1 ||
        !quick.data.rows[0][0].has_value() || *quick.data.rows[0][0] != "fast" || queryHit)
    {
        return Fail("DbPool::Query() did not read QueryNoReturn() data");
    }
    quick = pool.Query("SELECT v FROM quick_query_t WHERE id = 1;", &queryHit);
    if (!quick.ok || !queryHit || !quick.data.rows[0][0].has_value() || *quick.data.rows[0][0] != "fast")
    {
        return Fail("second table query should hit the query cache");
    }
    if (!pool.QueryNoReturn("DROP TABLE quick_query_t;"))
    {
        return Fail("DbPool::QueryNoReturn() failed to drop the quick query table");
    }
    std::shared_ptr<Sql::Connection> quickLease = pool.GetConnection();
    if (!quickLease)
    {
        return Fail("DbPool query APIs did not return the borrowed connection");
    }
    pool.ReConnection(std::move(quickLease));

    std::shared_ptr<Sql::Connection> conn = pool.GetConnection();
    if (conn == nullptr)
    {
        return Fail("DbPool::GetConnection() returned null");
    }
    Sql::Connection* originalConnection = conn.get();
    std::weak_ptr<Sql::Connection> connectionWatch = conn;
    if (conn.use_count() != 1)
    {
        return Fail("DbPool strongly retained a borrowed connection");
    }

    std::shared_ptr<Sql::SQLite::Connection> typedConnection =
        conn->AsShared<Sql::SQLite::Connection>();
    if (!typedConnection || typedConnection.get() != originalConnection || typedConnection.use_count() < 2)
    {
        return Fail("AsShared() did not share ownership with the pool");
    }
    Sql::QueryResult typedPing = typedConnection->Query("SELECT 1;");
    if (!typedPing.ok)
    {
        return Fail("downcast connection shared_ptr could not execute a query");
    }
    typedConnection.reset();
    if (conn.use_count() != 1)
    {
        return Fail("borrowed connection ownership count is unexpected");
    }

    if (!conn->QueryNoReturn("CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT);") ||
        !conn->QueryNoReturn("INSERT INTO t (v) VALUES ('pool');"))
    {
        return Fail("SQL through pooled connection failed");
    }

    Sql::QueryResult result = conn->Query("SELECT v FROM t;");
    if (!result.ok || result.status != Sql::QueryStatus::Success || result.data.table.columns.size() != 1 ||
        result.data.table.columns[0] != "v" ||
        result.data.table.formats.size() != 1 || result.data.table.formats[0] != Sql::DbType::String ||
        result.data.table.constraints.size() != 1 || !result.data.table.constraints[0].nullable ||
        result.data.rows.size() != 1 || result.data.rows[0].size() != 1 ||
        !result.data.rows[0][0].has_value() || *result.data.rows[0][0] != "pool")
    {
        return Fail("query through pooled connection returned unexpected result");
    }

    if (!conn->QueryNoReturn("CREATE TABLE dml_t (id INTEGER PRIMARY KEY, v TEXT);") ||
        !Succeeded(conn->Insert("dml_t", {{"v", "a"}})) ||
        !Succeeded(conn->Update("dml_t", {{"v", "b"}}, {{"v", Sql::DbCompareOp::Equal, "a"}})) ||
        !Succeeded(conn->DeleteWhere("dml_t", {{"v", Sql::DbCompareOp::Equal, "b"}})) ||
        !Succeeded(conn->Insert("dml_t", {{"v", "c"}})) ||
        !Succeeded(conn->Delete("dml_t")))
    {
        return Fail("DML helpers on Connection failed");
    }
    Sql::QueryResult dmlCount = conn->Query("SELECT COUNT(*) FROM dml_t;");
    if (!dmlCount.ok || dmlCount.data.rows.size() != 1 || !dmlCount.data.rows[0][0].has_value() ||
        *dmlCount.data.rows[0][0] != "0")
    {
        return Fail("DML helpers did not change dml_t as expected");
    }

    const std::string payload = "x'); DROP TABLE inj_t; --";
    if (!conn->QueryNoReturn("CREATE TABLE inj_t (id INTEGER PRIMARY KEY, v TEXT);") ||
        !Succeeded(conn->Insert("inj_t", {{"v", payload}})) ||
        !Succeeded(conn->Insert("inj_t", {{"v", "a"}})) ||
        !Succeeded(conn->Insert("inj_t", {{"v", "b"}})))
    {
        return Fail("SQL injection test setup failed");
    }

    Sql::QueryResult injectedRows = conn->Query("SELECT v FROM inj_t;");
    bool payloadStored = false;
    if (injectedRows.ok)
    {
        for (const Sql::QueryRow& row : injectedRows.data.rows)
        {
            if (row.size() == 1 && row[0].has_value() && *row[0] == payload)
            {
                payloadStored = true;
                break;
            }
        }
    }
    if (!payloadStored)
    {
        return Fail("quoted value was not stored literally");
    }

    if (!Succeeded(conn->DeleteWhere("inj_t", {{"v", Sql::DbCompareOp::Equal, "x' OR '1'='1"}})))
    {
        return Fail("DeleteWhere() failed on safe condition value");
    }
    Sql::QueryResult injectionCount = conn->Query("SELECT COUNT(*) FROM inj_t;");
    if (!injectionCount.ok || injectionCount.data.rows.size() != 1 ||
        !injectionCount.data.rows[0][0].has_value() || *injectionCount.data.rows[0][0] != "3")
    {
        return Fail("SQL injection condition changed the wrong rows");
    }

    if (!Succeeded(conn->DeleteWhere("inj_t", {{"v", Sql::DbCompareOp::Equal, payload}})))
    {
        return Fail("DeleteWhere() failed on payload value");
    }
    injectionCount = conn->Query("SELECT COUNT(*) FROM inj_t;");
    if (!injectionCount.ok || injectionCount.data.rows.size() != 1 ||
        !injectionCount.data.rows[0][0].has_value() || *injectionCount.data.rows[0][0] != "2")
    {
        return Fail("escaped payload did not delete exactly one row");
    }

    if (conn->Insert("bad-table;", {{"v", "x"}}) != Sql::DbResult::InvalidParam)
    {
        return Fail("invalid identifier was not rejected");
    }

    if (!conn->IsRawQueryEnabled())
    {
        return Fail("raw Query interface should be enabled by default");
    }
    conn->SetRawQueryEnabled(false);
    if (conn->IsRawQueryEnabled())
    {
        return Fail("raw Query disable switch failed");
    }
    Sql::QueryResult blocked = conn->Query("SELECT 1;");
    if (blocked.ok || blocked.status != Sql::QueryStatus::Disabled || blocked.error.empty())
    {
        return Fail("disabled Query() should fail");
    }
    if (!Succeeded(conn->Insert("t", {{"v", "raw-off"}})) ||
        !Succeeded(conn->DeleteWhere("t", {{"v", Sql::DbCompareOp::Equal, "raw-off"}})))
    {
        return Fail("DML helpers should still work while raw Query is disabled");
    }
    conn->SetRawQueryEnabled(true);
    if (!conn->IsRawQueryEnabled())
    {
        return Fail("raw Query re-enable failed");
    }
    Sql::QueryResult afterEnable = conn->Query("SELECT COUNT(*) FROM t;");
    if (!afterEnable.ok || afterEnable.status != Sql::QueryStatus::Success || afterEnable.data.rows.size() != 1 ||
        !afterEnable.data.rows[0][0].has_value() ||
        *afterEnable.data.rows[0][0] != "1")
    {
        return Fail("Query() did not work after re-enabling");
    }

    if (!conn->IsDDLEnabled())
    {
        return Fail("DDL interface should be enabled by default");
    }
    if (!Succeeded(conn->Create("ddl_t", "id INTEGER PRIMARY KEY")) ||
        !Succeeded(conn->Alter("ddl_t", "ADD COLUMN v TEXT")))
    {
        return Fail("DDL helpers failed");
    }
    Sql::QueryResult altered = conn->Query("SELECT v FROM ddl_t;");
    if (!altered.ok)
    {
        return Fail("Alter() did not add the column");
    }

    conn->SetDDLEnabled(false);
    if (conn->IsDDLEnabled() || conn->Drop("ddl_t") != Sql::DbResult::Disabled ||
        conn->ExecuteDDL("DROP TABLE ddl_t;") != Sql::DbResult::Disabled)
    {
        return Fail("DDL disable switch did not block DDL interfaces");
    }
    Sql::QueryResult stillExists = conn->Query("SELECT COUNT(*) FROM ddl_t;");
    if (!stillExists.ok)
    {
        return Fail("disabled DDL still changed the schema");
    }

    conn->SetDDLEnabled(true);
    if (!conn->IsDDLEnabled() || !Succeeded(conn->Drop("ddl_t")))
    {
        return Fail("Drop() did not work after re-enabling DDL");
    }
    Sql::QueryResult afterDrop = conn->Query("SELECT COUNT(*) FROM ddl_t;");
    if (afterDrop.ok)
    {
        return Fail("Drop() did not drop the table");
    }
    if (!Succeeded(conn->ExecuteDDL("CREATE TABLE ddl_raw_t (id INTEGER);")) ||
        !Succeeded(conn->Drop("ddl_raw_t")))
    {
        return Fail("ExecuteDDL() did not work after re-enabling");
    }

    pool.ReConnection(std::move(conn));
    if (connectionWatch.expired())
    {
        return Fail("idle pool did not retain the returned connection");
    }

    bool delivered = false;
    const Sql::DbPoolResult accepted = pool.WaitForConnection(
        [&pool, &delivered, originalConnection](std::shared_ptr<Sql::Connection> leased)
        {
            if (leased == nullptr)
            {
                return;
            }
            if (leased.get() != originalConnection || leased.use_count() != 1)
            {
                pool.ReConnection(std::move(leased));
                return;
            }
            Sql::QueryResult count = leased->Query("SELECT COUNT(*) FROM t;");
            delivered = count.ok && count.data.rows.size() == 1 && count.data.rows[0][0].has_value() &&
                        *count.data.rows[0][0] == "1";
            pool.ReConnection(std::move(leased));
        });

    if (accepted != Sql::DbPoolResult::Success || !delivered)
    {
        return Fail("WaitForConnection() did not immediately hand over the idle connection");
    }
    if (pool.WaitQueueSize() != 0)
    {
        return Fail("wait queue should be empty after immediate delivery");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::shutdown() failed");
    }
    if (!connectionWatch.expired())
    {
        return Fail("shutdown() did not release idle connections");
    }

    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() after shutdown failed");
    }
    std::weak_ptr<Sql::Connection> abandonedWatch;
    {
        std::shared_ptr<Sql::Connection> abandoned = pool.GetConnection();
        if (!abandoned || abandoned.use_count() != 1)
        {
            return Fail("reinitialized pool did not lend a shared connection");
        }
        abandonedWatch = abandoned;
    }
    if (!abandonedWatch.expired())
    {
        return Fail("pool strongly retained a connection after the caller dropped it");
    }
    std::shared_ptr<Sql::Connection> replacement = pool.GetConnection();
    if (!replacement || replacement.use_count() != 1)
    {
        return Fail("pool did not reclaim capacity after a borrowed connection expired");
    }
    pool.ReConnection(std::move(replacement));
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool second shutdown() failed");
    }

    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() before shutdown invalidation test failed");
    }
    std::shared_ptr<Sql::Connection> activeBorrowed = pool.GetConnection();
    if (!activeBorrowed)
    {
        pool.shutdown();
        return Fail("DbPool did not lend a connection for shutdown invalidation test");
    }
    std::weak_ptr<Sql::Connection> activeBorrowedWatch = activeBorrowed;
    if (pool.shutdown() != Sql::DbPoolResult::ClosedWithBorrowed)
    {
        return Fail("shutdown() should report a connection that is still borrowed");
    }
    if (activeBorrowed->IsConnected() || activeBorrowed->Ping())
    {
        return Fail("shutdown() did not invalidate the borrowed connection");
    }
    if (activeBorrowedWatch.expired())
    {
        return Fail("shutdown() released the caller-owned shared_ptr unexpectedly");
    }
    if (pool.GetConnection() != nullptr)
    {
        return Fail("shutdown() still allowed borrowing connections");
    }
    if (pool.WaitForConnection([](std::shared_ptr<Sql::Connection>) {}) != Sql::DbPoolResult::NotInitialized)
    {
        return Fail("shutdown() still accepted connection waiters");
    }
    activeBorrowed.reset();
    if (!activeBorrowedWatch.expired())
    {
        return Fail("invalidated borrowed connection did not expire with its last shared_ptr");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after releasing invalidated connection failed");
    }

    std::printf("dbpool generic pool smoke test passed\n");
    return 0;
}
