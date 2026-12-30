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
        defaults.maxCachedRows == 0 || defaults.maxCachedQueries == 0 ||
        defaults.cacheTtlSeconds != 24U * 60U * 60U)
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
    config.cache.maxCachedRows = 2;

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
    invalidConfig.cache.maxCachedQueries = 0;
    if (pool.init<Sql::SQLite::Connection>(invalidConfig, sqliteConfig) != Sql::DbPoolResult::InvalidParam)
    {
        return Fail("cache configuration with zero query cache entries should be rejected");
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

    const auto readRow = [&pool](const std::string& table, const std::vector<Sql::DbFieldValue>& primaryKey,
                                 bool& hit)
    { return pool.SelectCachedRow(table, primaryKey, &hit); };
    const auto directQuery = [&pool](const std::string& sql)
    {
        std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
        if (!connection)
        {
            return Sql::QueryResult{};
        }
        Sql::QueryResult result = connection->Query(sql);
        pool.ReConnection(std::move(connection));
        return result;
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
        return Fail("LRU setup read of items row 2 failed");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("items row 1 should remain cached");
    }
    Sql::QueryResult row3 = readRow("items", {{"id", "3"}}, hit);
    if (!row3.ok || hit || Cell(row3, 0, 1) != "three")
    {
        return Fail("LRU capacity read of items row 3 failed");
    }
    row1 = readRow("items", {{"id", "1"}}, hit);
    if (!row1.ok || !hit)
    {
        return Fail("LRU evicted items row 1 unexpectedly");
    }
    row2 = readRow("items", {{"id", "2"}}, hit);
    if (!row2.ok || hit || Cell(row2, 0, 1) != "two")
    {
        return Fail("LRU did not evict the least recently used row");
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
    if (!row2.ok || hit || !row2.data.rows.empty())
    {
        return Fail("empty row lookup should not be cached");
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

    fs::remove(dbPath, cleanupError);
    std::printf("dbpool cache smoke test passed\n");
    return 0;
}
