/// @file        dbpool_cache_smoke.cpp
/// @brief       连接池热点表主键行缓存冒烟测试
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "DbPoolCache.h"
#include "SQLite_Connection.h"

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    namespace fs = std::filesystem;

    int Fail(const std::string& what)
    {
        std::printf("dbpool cache smoke test FAILED: %s\n", what.c_str());
        return 1;
    }

    std::string Cell(const Sql::QueryResult& result, std::size_t row, std::size_t column)
    {
        if (!result.ok || result.data.rows.size() <= row || result.data.rows[row].size() <= column ||
            !result.data.rows[row][column].has_value())
        {
            return {};
        }
        return *result.data.rows[row][column];
    }
} // namespace

int main()
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dbPath = fs::current_path() / ("dbpool_cache_smoke_" + std::to_string(suffix) + ".db");
    std::error_code cleanupError;
    fs::remove(dbPath, cleanupError);

    Sql::DbPoolCacheConfig defaults;
    if (!defaults.enabled || defaults.hotWindowSeconds == 0 || defaults.hotTableCount == 0 ||
        defaults.maxCachedRows == 0 || defaults.cacheTtlSeconds != 24U * 60U * 60U)
    {
        return Fail("unexpected cache default configuration");
    }

    Sql::DbPoolConfig config;
    config.initSize = 1;
    config.maxSize = 1;
    config.idleTimeoutSeconds = 60;
    config.waitQueueMax = 4;
    config.cache.enabled = true;
    config.cache.hotWindowSeconds = 60;
    config.cache.hotTableCount = 1;
    config.cache.maxCachedRows = 64;

    Sql::SQLite::Config sqliteConfig;
    sqliteConfig.path = dbPath.u8string();

    Sql::DbPool& pool = Sql::DbPool::Instance();

    Sql::DbPoolConfig invalidConfig = config;
    invalidConfig.cache.hotWindowSeconds = 0;
    if (pool.init<Sql::SQLite::Connection>(invalidConfig, sqliteConfig) != Sql::DbPoolResult::InvalidParam)
    {
        return Fail("cache configuration with zero hot window should be rejected");
    }
    invalidConfig = config;
    invalidConfig.cache.maxCachedRows = 0;
    if (pool.init<Sql::SQLite::Connection>(invalidConfig, sqliteConfig) != Sql::DbPoolResult::InvalidParam)
    {
        return Fail("cache configuration with zero cached rows should be rejected");
    }
    invalidConfig = config;
    invalidConfig.cache.cacheTtlSeconds = 0;
    if (pool.init<Sql::SQLite::Connection>(invalidConfig, sqliteConfig) != Sql::DbPoolResult::InvalidParam)
    {
        return Fail("cache configuration with zero TTL should be rejected");
    }
    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() with cache failed");
    }

    Sql::SQLite::Connection directConnection(true);
    if (!directConnection.Connect(sqliteConfig))
    {
        return Fail("independent SQLite connection for write-through checks failed");
    }
    const auto readRow = [&pool](const std::string& table, const std::vector<Sql::DbFieldValue>& primaryKey,
                                 bool& hit)
    { return pool.SelectCachedRow(table, primaryKey, &hit); };
    const auto directQuery = [&directConnection](const std::string& sql)
    {
        return directConnection.Query(sql);
    };
    const auto insertItem = [&pool](const std::string& id, const std::string& name, const std::string& score)
    { return pool.InsertCachedRow("items", {{"id", id}, {"name", name}, {"score", score}}); };

    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection ||
            connection->Create("items", "id INTEGER PRIMARY KEY, name TEXT, score INTEGER") !=
                Sql::DbResult::Success ||
            connection->Create("other_items", "id INTEGER PRIMARY KEY, note TEXT") != Sql::DbResult::Success ||
            connection->Create("composite_items", "a INTEGER, b TEXT, note TEXT, PRIMARY KEY (a, b)") !=
                Sql::DbResult::Success ||
            connection->Create("no_pk", "value TEXT") != Sql::DbResult::Success)
        {
            return Fail("creating cache test tables failed");
        }
        pool.ReConnection(std::move(connection));
    }

    if (insertItem("1", "one", "10") != Sql::DbResult::Success ||
        insertItem("2", "two", "20") != Sql::DbResult::Success ||
        insertItem("3", "three", "30") != Sql::DbResult::Success)
    {
        return Fail("cached inserts failed");
    }
    Sql::QueryResult direct = directQuery("SELECT COUNT(*) FROM items;");
    if (!direct.ok || Cell(direct, 0, 0) != "3")
    {
        return Fail("cached inserts were not written through to the database");
    }

    bool queryHit = true;
    Sql::QueryResult queryResult = pool.Query("SELECT name FROM items WHERE id = 1;", &queryHit);
    if (!queryResult.ok || queryHit || Cell(queryResult, 0, 0) != "one")
    {
        return Fail("first DbPool::Query() should miss the query cache");
    }
    queryResult = pool.Query("SELECT name FROM items WHERE id = 1;", &queryHit);
    if (!queryResult.ok || !queryHit || Cell(queryResult, 0, 0) != "one")
    {
        return Fail("second DbPool::Query() should hit the query cache");
    }

    // 由连接池借出的 Connection 执行成功的 SELECT 也应写入查询结果缓存
    const std::string borrowedRawSql = "SELECT score FROM items WHERE id = 1;";
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed raw query failed");
        }
        Sql::QueryResult result = connection->Query(borrowedRawSql);
        if (!result.ok || Cell(result, 0, 0) != "10")
        {
            pool.ReConnection(std::move(connection));
            return Fail("borrowed Connection::Query() failed");
        }
        pool.ReConnection(std::move(connection));
    }
    queryHit = false;
    queryResult = pool.Query(borrowedRawSql, &queryHit);
    if (!queryResult.ok || !queryHit || Cell(queryResult, 0, 0) != "10")
    {
        return Fail("SELECT executed by a borrowed connection was not recorded in the query cache");
    }

    const std::string borrowedSelectSql = "select name, score from items;";
    Sql::QueryResult borrowedSelectResult;
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed select helper failed");
        }
        borrowedSelectResult =
            connection->Select(std::vector<std::string>{"name", "score"}, "items");
        if (!borrowedSelectResult.ok || borrowedSelectResult.data.rows.size() != 3)
        {
            pool.ReConnection(std::move(connection));
            return Fail("borrowed Connection::Select() failed");
        }
        pool.ReConnection(std::move(connection));
    }
    queryHit = false;
    queryResult = pool.Query(borrowedSelectSql, &queryHit);
    if (!queryResult.ok || !queryHit || queryResult.data.rows != borrowedSelectResult.data.rows)
    {
        return Fail("SELECT helper executed by a borrowed connection was not recorded in the query cache");
    }

    const std::string standaloneSql = "SELECT score AS standalone_score FROM items WHERE id = 1;";
    {
        Sql::SQLite::Connection standalone(true);
        if (!standalone.Connect(sqliteConfig))
        {
            return Fail("standalone SQLite connection for cache isolation test failed");
        }
        Sql::QueryResult result = standalone.Query(standaloneSql);
        standalone.Close();
        if (!result.ok || Cell(result, 0, 0) != "10")
        {
            return Fail("standalone Connection::Query() failed");
        }
    }
    queryHit = true;
    queryResult = pool.Query(standaloneSql, &queryHit);
    if (!queryResult.ok || queryHit || Cell(queryResult, 0, 0) != "10")
    {
        return Fail("standalone Connection query was unexpectedly recorded in the pool cache");
    }

    bool hit = true;
    Sql::QueryResult row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit || row1.data.rows.size() != 1 || Cell(row1, 0, 1) != "one")
    {
        return Fail("first cache read of items row 1 failed");
    }
    hit = false;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit || Cell(row1, 0, 1) != "one")
    {
        return Fail("second cache read of items row 1 did not hit");
    }

    Sql::QueryResult row2 = readRow("items", {{"id", "2"}}, hit);
    if (!row2.ok || hit || Cell(row2, 0, 1) != "two")
    {
        return Fail("cache read of items row 2 failed");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 should remain cached");
    }
    Sql::QueryResult row3 = readRow("items", {{"id", "3"}}, hit);
    if (!row3.ok || hit || Cell(row3, 0, 1) != "three")
    {
        return Fail("cache read of items row 3 failed");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 should remain cached");
    }
    row2 = readRow("items", {{"id", "2"}}, hit);
    if (!row2.ok || !hit || Cell(row2, 0, 1) != "two")
    {
        return Fail("items row 2 should remain cached");
    }

    if (pool.UpdateCachedRow("items", {{"name", "ONE"}}, {{"id", "1"}}) != Sql::DbResult::Success)
    {
        return Fail("cached update failed");
    }
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit || Cell(row1, 0, 1) != "ONE")
    {
        return Fail("cached update did not invalidate the table cache");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 was not cached after the update");
    }
    direct = directQuery("SELECT name FROM items WHERE id = 1;");
    if (!direct.ok || Cell(direct, 0, 0) != "ONE")
    {
        return Fail("cached update was not written through to the database");
    }
    queryHit = true;
    queryResult = pool.Query("SELECT name FROM items WHERE id = 1;", &queryHit);
    if (!queryResult.ok || queryHit || Cell(queryResult, 0, 0) != "ONE")
    {
        return Fail("cached update did not invalidate the query cache");
    }

    if (pool.DeleteCachedRow("items", {{"id", "2"}}) != Sql::DbResult::Success)
    {
        return Fail("cached delete failed");
    }
    hit = true;
    row2 = readRow("items", {{"id", "2"}}, hit);
    if (!row2.ok || hit || !row2.data.rows.empty())
    {
        return Fail("deleted row was returned from the cache");
    }
    row2 = readRow("items", {{"id", "2"}}, hit);
    if (!row2.ok || !hit || !row2.data.rows.empty())
    {
        return Fail("empty SELECT result should be cached in the unified cache");
    }
    direct = directQuery("SELECT COUNT(*) FROM items WHERE id = 2;");
    if (!direct.ok || Cell(direct, 0, 0) != "0")
    {
        return Fail("cached delete was not written through to the database");
    }

    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("items row 1 should miss after the cached delete");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 was not cached before the insert invalidation test");
    }
    if (insertItem("4", "four", "40") != Sql::DbResult::Success)
    {
        return Fail("cached insert for invalidation test failed");
    }
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("cached insert did not invalidate the table cache");
    }

    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 was not cached before InvalidateCachedTable()");
    }
    pool.InvalidateCachedTable("items");
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("InvalidateCachedTable() did not clear the table cache");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 was not re-cached after invalidation");
    }

    hit = true;
    Sql::QueryResult noPk = readRow("no_pk", {{"value", "x"}}, hit);
    if (noPk.ok || noPk.status != Sql::QueryStatus::InvalidParam || hit)
    {
        return Fail("table without a primary key should reject cached row reads");
    }
    if (pool.InsertCachedRow("no_pk", {{"value", "x"}}) != Sql::DbResult::InvalidParam)
    {
        return Fail("table without a primary key should reject cached inserts");
    }
    hit = true;
    Sql::QueryResult badPk = readRow("items", {{"name", "one"}}, hit);
    if (badPk.ok || badPk.status != Sql::QueryStatus::InvalidParam || hit)
    {
        return Fail("invalid primary key fields should be rejected");
    }

    // items 已修改 6 次；向 other_items 写入 7 次后它应成为新的唯一热点表
    for (int i = 1; i <= 7; ++i)
    {
        if (pool.InsertCachedRow("other_items",
                                 {{"id", std::to_string(i)}, {"note", "note-" + std::to_string(i)}}) !=
            Sql::DbResult::Success)
        {
            return Fail("cached inserts for hot-table switch failed");
        }
    }
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("items should not be cached after other_items becomes the hottest table");
    }
    hit = false;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("a non-hot table should not be re-cached");
    }
    hit = true;
    Sql::QueryResult other = readRow("other_items", {{"id", "1"}}, hit);
    if (!other.ok || hit || Cell(other, 0, 1) != "note-1")
    {
        return Fail("hot table other_items row 1 read failed");
    }
    other = readRow("other_items", {{"id", "1"}}, hit);
    if (!other.ok || !hit || Cell(other, 0, 1) != "note-1")
    {
        return Fail("other_items row 1 did not hit the cache");
    }

    pool.ClearCache();
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("ClearCache() did not clear cached rows and modification statistics");
    }

    if (pool.InsertCachedRow("composite_items", {{"a", "1"}, {"b", "x"}, {"note", "first"}}) !=
        Sql::DbResult::Success)
    {
        return Fail("cached insert for composite primary key failed");
    }
    hit = true;
    Sql::QueryResult composite = readRow("composite_items", {{"b", "x"}, {"a", "1"}}, hit);
    if (!composite.ok || hit || Cell(composite, 0, 2) != "first")
    {
        return Fail("composite primary key cache read failed");
    }
    composite = readRow("composite_items", {{"a", "1"}, {"b", "x"}}, hit);
    if (!composite.ok || !hit || Cell(composite, 0, 2) != "first")
    {
        return Fail("composite primary key cache key was not normalized");
    }

    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after cache tests failed");
    }

    // 统一缓存容量：SelectCachedRow 与 Query 共用同一份 SQL 缓存，并按总缓存行数淘汰
    config.cache.maxCachedRows = 2;
    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() for unified cache LRU test failed");
    }
    if (pool.InsertCachedRow("items", {{"id", "2"}, {"name", "two"}, {"score", "20"}}) !=
        Sql::DbResult::Success)
    {
        return Fail("restoring items row 2 for unified cache LRU test failed");
    }

    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit || Cell(row1, 0, 1) != "ONE")
    {
        return Fail("first unified cache SelectCachedRow read failed");
    }
    queryHit = false;
    queryResult = pool.Query("select * from items where id = '1';", &queryHit);
    if (!queryResult.ok || !queryHit || Cell(queryResult, 0, 1) != "ONE")
    {
        return Fail("SelectCachedRow and DbPool::Query did not share the same cache entry");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("shared SelectCachedRow entry was not readable from SelectCachedRow");
    }

    row2 = readRow("items", {{"id", "2"}}, hit);
    if (!row2.ok || hit || Cell(row2, 0, 1) != "two")
    {
        return Fail("unified cache LRU read of items row 2 failed");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 should remain cached before unified cache LRU eviction");
    }
    row3 = readRow("items", {{"id", "3"}}, hit);
    if (!row3.ok || hit || Cell(row3, 0, 1) != "three")
    {
        return Fail("unified cache LRU read of items row 3 failed");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("unified cache LRU evicted items row 1 unexpectedly");
    }
    row2 = readRow("items", {{"id", "2"}}, hit);
    if (!row2.ok || hit || Cell(row2, 0, 1) != "two")
    {
        return Fail("unified cache did not evict the least recently used SQL entry");
    }

    pool.ClearCache();
    const std::string tooManyRowsSql = "SELECT id FROM items ORDER BY id;";
    queryHit = true;
    queryResult = pool.Query(tooManyRowsSql, &queryHit);
    if (!queryResult.ok || queryHit || queryResult.data.rows.size() <= 2)
    {
        return Fail("first too-large SELECT query failed");
    }
    queryHit = true;
    queryResult = pool.Query(tooManyRowsSql, &queryHit);
    if (!queryResult.ok || queryHit)
    {
        return Fail("SELECT result larger than maxCachedRows should not be cached");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after unified cache LRU test failed");
    }

    // 重新初始化并用 2 秒时间窗验证热点表与缓存会随最近修改过期
    config.cache.hotWindowSeconds = 2;
    config.cache.maxCachedRows = 8;
    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() for cache time-window test failed");
    }
    if (insertItem("5", "five", "50") != Sql::DbResult::Success)
    {
        return Fail("cached insert for time-window test failed");
    }
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("items row 1 should miss before time-window expiry");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 should hit before time-window expiry");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2300));
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("items row 1 should miss after the hot-table time window expires");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after cache time-window test failed");
    }

    // 短 TTL 验证：查询结果按行缓存，整组行命中才返回；每次命中刷新时间
    config.cache.hotWindowSeconds = 60;
    config.cache.cacheTtlSeconds = 2;
    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() for cache TTL test failed");
    }
    const std::string multiRowSql = "SELECT id, name FROM items ORDER BY id;";
    queryHit = true;
    queryResult = pool.Query(multiRowSql, &queryHit);
    if (!queryResult.ok || queryHit || queryResult.data.rows.size() < 2)
    {
        return Fail("first multi-row query should miss the query cache");
    }
    queryHit = false;
    queryResult = pool.Query(multiRowSql, &queryHit);
    if (!queryResult.ok || !queryHit || queryResult.data.rows.size() < 2)
    {
        return Fail("multi-row query should hit the row-split query cache");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    queryHit = false;
    queryResult = pool.Query(multiRowSql, &queryHit);
    if (!queryResult.ok || !queryHit)
    {
        return Fail("multi-row query cache should hit before TTL expiry");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    queryHit = false;
    queryResult = pool.Query(multiRowSql, &queryHit);
    if (!queryResult.ok || !queryHit)
    {
        return Fail("using the query cache should refresh its row TTL");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    queryHit = true;
    queryResult = pool.Query(multiRowSql, &queryHit);
    if (!queryResult.ok || queryHit)
    {
        return Fail("row-split query cache should expire after TTL");
    }

    if (insertItem("6", "six", "60") != Sql::DbResult::Success)
    {
        return Fail("cached insert for row-cache TTL test failed");
    }
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("items row 1 should miss before primary-key row TTL test");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 should hit before primary-key row TTL test");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("primary-key row cache should expire after TTL");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after cache TTL test failed");
    }

    // 借出连接的写入也应计入修改频率，与缓存写接口共用热点表选择
    config.cache.hotWindowSeconds = 60;
    config.cache.cacheTtlSeconds = 60;
    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() for borrowed write frequency test failed");
    }
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed write frequency test failed");
        }
        if (connection->Create("frequency_a", "id INTEGER PRIMARY KEY, v TEXT") != Sql::DbResult::Success ||
            connection->Create("frequency_b", "id INTEGER PRIMARY KEY, v TEXT") != Sql::DbResult::Success ||
            !connection->QueryNoReturn("INSERT INTO frequency_a (id, v) VALUES (1, 'a0');") ||
            !connection->QueryNoReturn("INSERT INTO frequency_b (id, v) VALUES (1, 'b0');"))
        {
            pool.ReConnection(std::move(connection));
            return Fail("creating borrowed write frequency test data failed");
        }
        pool.ReConnection(std::move(connection));
    }
    pool.ClearCache();

    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed QueryNoReturn() frequency test failed");
        }
        const bool updated =
            connection->QueryNoReturn("UPDATE frequency_a SET v = 'a1' WHERE id = 1;");
        pool.ReConnection(std::move(connection));
        if (!updated)
        {
            return Fail("borrowed Connection::QueryNoReturn() failed in frequency test");
        }
    }
    hit = true;
    row1 = readRow("frequency_a", {{"id", "1"}}, hit);
    if (!row1.ok || hit || Cell(row1, 0, 1) != "a1")
    {
        return Fail("borrowed Connection write was not counted toward modification frequency");
    }
    row1 = readRow("frequency_a", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("borrowed Connection write did not make frequency_a a hot table");
    }

    if (!pool.QueryNoReturn("UPDATE frequency_b SET v = 'b1' WHERE id = 1;"))
    {
        return Fail("DbPool::QueryNoReturn() failed in borrowed frequency test");
    }
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed non-SELECT Query() frequency test failed");
        }
        Sql::QueryResult updated =
            connection->Query("UPDATE \"frequency_b\" SET v = 'b2' WHERE id = 1;");
        pool.ReConnection(std::move(connection));
        if (!updated.ok)
        {
            return Fail("borrowed non-SELECT Connection::Query() failed in frequency test");
        }
    }
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed DML helper frequency test failed");
        }
        const Sql::DbResult updated = connection->Update(
            "frequency_b", {{"v", "b3"}}, {{"id", Sql::DbCompareOp::Equal, "1"}});
        pool.ReConnection(std::move(connection));
        if (updated != Sql::DbResult::Success)
        {
            return Fail("borrowed Connection::Update() failed in frequency test");
        }
    }

    hit = true;
    Sql::QueryResult rowB = readRow("frequency_b", {{"id", "1"}}, hit);
    if (!rowB.ok || hit || Cell(rowB, 0, 1) != "b3")
    {
        return Fail("borrowed writes were not counted toward frequency_b modification frequency");
    }
    rowB = readRow("frequency_b", {{"id", "1"}}, hit);
    if (!rowB.ok || !hit)
    {
        return Fail("frequency_b row was not cached after borrowed writes");
    }
    hit = true;
    row1 = readRow("frequency_a", {{"id", "1"}}, hit);
    if (!row1.ok || hit || Cell(row1, 0, 1) != "a1")
    {
        return Fail("frequency_b writes did not displace frequency_a from the hot table");
    }
    row1 = readRow("frequency_a", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("non-hot frequency_a should not be re-cached after borrowed writes");
    }

    pool.ClearCache();
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed non-SELECT Query() frequency test failed");
        }
        Sql::QueryResult updated =
            connection->Query("UPDATE \"frequency_b\" SET v = 'b-query' WHERE id = 1;");
        pool.ReConnection(std::move(connection));
        if (!updated.ok)
        {
            return Fail("borrowed non-SELECT Connection::Query() failed in isolated frequency test");
        }
    }
    hit = true;
    rowB = readRow("frequency_b", {{"id", "1"}}, hit);
    if (!rowB.ok || hit || Cell(rowB, 0, 1) != "b-query")
    {
        return Fail("non-SELECT Query executed by a borrowed connection was not counted toward frequency");
    }
    rowB = readRow("frequency_b", {{"id", "1"}}, hit);
    if (!rowB.ok || !hit)
    {
        return Fail("non-SELECT Query executed by a borrowed connection did not make frequency_b hot");
    }

    pool.ClearCache();
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed DML helper isolated frequency test failed");
        }
        const Sql::DbResult updated = connection->Update(
            "frequency_b", {{"v", "b-helper"}}, {{"id", Sql::DbCompareOp::Equal, "1"}});
        pool.ReConnection(std::move(connection));
        if (updated != Sql::DbResult::Success)
        {
            return Fail("borrowed Connection::Update() failed in isolated frequency test");
        }
    }
    hit = true;
    rowB = readRow("frequency_b", {{"id", "1"}}, hit);
    if (!rowB.ok || hit || Cell(rowB, 0, 1) != "b-helper")
    {
        return Fail("borrowed DML helper write was not counted toward modification frequency");
    }
    rowB = readRow("frequency_b", {{"id", "1"}}, hit);
    if (!rowB.ok || !hit)
    {
        return Fail("borrowed DML helper write did not make frequency_b a hot table");
    }

    pool.ClearCache();
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed raw INSERT frequency test failed");
        }
        const bool inserted = connection->QueryNoReturn(
            "INSERT INTO frequency_b (id, v) VALUES (2, 'b-insert');");
        pool.ReConnection(std::move(connection));
        if (!inserted)
        {
            return Fail("borrowed raw INSERT failed in frequency test");
        }
    }
    hit = true;
    rowB = readRow("frequency_b", {{"id", "2"}}, hit);
    if (!rowB.ok || hit || Cell(rowB, 0, 1) != "b-insert")
    {
        return Fail("borrowed raw INSERT was not counted toward modification frequency");
    }
    rowB = readRow("frequency_b", {{"id", "2"}}, hit);
    if (!rowB.ok || !hit)
    {
        return Fail("borrowed raw INSERT did not make frequency_b a hot table");
    }

    pool.ClearCache();
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Fail("GetConnection() for borrowed raw DELETE frequency test failed");
        }
        const bool deleted =
            connection->QueryNoReturn("DELETE FROM frequency_b WHERE id = 2;");
        pool.ReConnection(std::move(connection));
        if (!deleted)
        {
            return Fail("borrowed raw DELETE failed in frequency test");
        }
    }
    hit = true;
    rowB = readRow("frequency_b", {{"id", "1"}}, hit);
    if (!rowB.ok || hit || Cell(rowB, 0, 1) != "b-helper")
    {
        return Fail("borrowed raw DELETE was not counted toward modification frequency");
    }
    rowB = readRow("frequency_b", {{"id", "1"}}, hit);
    if (!rowB.ok || !hit)
    {
        return Fail("borrowed raw DELETE did not make frequency_b a hot table");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after borrowed write frequency test failed");
    }

    config.cache.enabled = false;
    if (pool.init<Sql::SQLite::Connection>(config, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() with cache disabled failed");
    }
    hit = true;
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit || Cell(row1, 0, 1) != "ONE")
    {
        return Fail("cache-disabled read failed");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || hit)
    {
        return Fail("cache-disabled read unexpectedly hit the cache");
    }
    queryHit = true;
    queryResult = pool.Query("SELECT name FROM items WHERE id = 1;", &queryHit);
    if (!queryResult.ok || queryHit || Cell(queryResult, 0, 0) != "ONE")
    {
        return Fail("cache-disabled DbPool::Query() failed");
    }
    queryResult = pool.Query("SELECT name FROM items WHERE id = 1;", &queryHit);
    if (!queryResult.ok || queryHit)
    {
        return Fail("cache-disabled DbPool::Query() unexpectedly hit the cache");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after cache-disabled test failed");
    }

    directConnection.Close();
    fs::remove(dbPath, cleanupError);
    std::printf("dbpool cache smoke test passed\n");
    return 0;
}
