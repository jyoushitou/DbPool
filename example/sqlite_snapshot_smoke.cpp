/// @file        sqlite_snapshot_smoke.cpp
/// @brief       SQLite -> SQLite 数据库快照冒烟测试：结构、数据、约束、对象、保留与双模式
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "SQLite_Backup.h"
#include "SQLite_Connection.h"

#include <algorithm>
#include <any>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace
{
    namespace fs = std::filesystem;

    int Fail(const std::string& what)
    {
        std::printf("dbpool sqlite snapshot smoke test FAILED: %s\n", what.c_str());
        return 1;
    }

    bool Exec(Sql::SQLite::Connection& connection, const std::string& sql)
    {
        const Sql::QueryResult result = connection.Query(sql);
        if (!result.ok)
        {
            std::printf("SQL failed: %s\n  %s\n", result.error.c_str(), sql.c_str());
        }
        return result.ok;
    }

    std::string Scalar(Sql::SQLite::Connection& connection, const std::string& sql)
    {
        const Sql::QueryResult result = connection.Query(sql);
        if (!result.ok || result.data.rows.empty() || result.data.rows[0].empty() ||
            !result.data.rows[0][0].has_value())
        {
            return {};
        }
        return *result.data.rows[0][0];
    }

    bool Open(Sql::SQLite::Connection& connection, const fs::path& path)
    {
        Sql::SQLite::Config config;
        config.path = path.u8string();
        return connection.Connect(config);
    }

    std::size_t CountSnapshotFiles(const fs::path& directory)
    {
        std::size_t count = 0;
        std::error_code error;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
        {
            if (it->is_regular_file(error) && it->path().extension() == ".sqlite")
            {
                ++count;
            }
        }
        return count;
    }

    std::string ReadHead(const fs::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            return {};
        }
        std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        return content;
    }

    std::string SnapshotPrefixFromTarget(const std::string& targetName)
    {
        std::string baseName = targetName;
        const std::size_t dash = baseName.rfind('-');
        if (dash != std::string::npos && dash + 1 < baseName.size() &&
            std::all_of(baseName.begin() + static_cast<std::ptrdiff_t>(dash + 1), baseName.end(),
                        [](const char ch) { return std::isdigit(static_cast<unsigned char>(ch)) != 0; }))
        {
            baseName.resize(dash);
        }
        if (baseName.size() < 19)
        {
            return {};
        }
        return baseName.substr(0, baseName.size() - 19);
    }

} // namespace

int main()
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path base = fs::current_path() / ("dbpool_sqlite_snapshot_smoke_" + std::to_string(suffix));
    const fs::path sourcePath = base / "source" / "app.db";
    const fs::path targetDirectory = base / "snapshots";
    const fs::path fileDirectory = base / "files";
    std::error_code cleanupError;
    fs::remove_all(base, cleanupError);
    if (!fs::create_directories(sourcePath.parent_path(), cleanupError) && cleanupError)
    {
        return Fail("无法创建测试目录");
    }

    {
        Sql::SQLite::Connection sourceConnection(false);
        if (!Open(sourceConnection, sourcePath))
        {
            return Fail("无法打开源 SQLite 数据库");
        }
        if (!Exec(sourceConnection,
                  "CREATE TABLE items ("
                  "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                  "name TEXT NOT NULL UNIQUE, "
                  "note TEXT, "
                  "price DECIMAL(10,2) DEFAULT 1.25, "
                  "payload BLOB, "
                  "active BOOLEAN NOT NULL DEFAULT 1, "
                  "created_at DATETIME DEFAULT CURRENT_TIMESTAMP);") ||
            !Exec(sourceConnection,
                  "CREATE TABLE child (a INTEGER NOT NULL, b TEXT NOT NULL, value REAL, PRIMARY KEY (a, b));") ||
            !Exec(sourceConnection, "CREATE INDEX idx_items_created ON items(created_at);") ||
            !Exec(sourceConnection, "CREATE UNIQUE INDEX uq_items_name_note ON items(name, note);") ||
            !Exec(sourceConnection,
                  "CREATE VIEW item_names AS SELECT id, name FROM items WHERE name <> 'hidden';") ||
            !Exec(sourceConnection,
                  "INSERT INTO items(id, name, note, price, payload, active, created_at) VALUES "
                  "(1, 'alpha', 'first', 12.50, X'00FF10', 1, '2026-01-02 03:04:05'), "
                  "(2, 'O''Brien', NULL, NULL, X'', 0, '2026-01-03 04:05:06'), "
                  "(3, '中文', 'x', 0.00, NULL, 1, NULL);") ||
            !Exec(sourceConnection,
                  "INSERT INTO child(a, b, value) VALUES (1, 'one', 1.5), (1, 'two', NULL), (2, 'one', -2.25);") ||
            !Exec(sourceConnection,
                  "CREATE TRIGGER trg_items_after_insert AFTER INSERT ON items "
                  "BEGIN UPDATE items SET note = COALESCE(note, 'created') WHERE id = NEW.id; END;"))
        {
            return Fail("无法创建源数据库内容");
        }

        Sql::SQLite::Config sourceConfig;
        sourceConfig.path = sourcePath.u8string();
        Sql::SQLite::SQLiteBackupComponent component;
        Sql::DbPoolBackupSource source;
        std::string error;
        if (!component.ResolveSource(std::any(sourceConfig), source, error) || !error.empty() ||
            source.type != Sql::DbPoolBackupSourceType::File)
        {
            return Fail("SQLite 备份源解析失败");
        }

        Sql::SQLite::Config targetConfig;
        targetConfig.path = targetDirectory.u8string();
        Sql::DbPoolBackupConfig backupConfig;
        backupConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        backupConfig.targetDatabaseType = "sqlite";
        backupConfig.targetConnectionConfig = targetConfig;
        backupConfig.maxBackups = 2;

        Sql::DbPoolBackupReport report;
        if (!component.Backup(source, backupConfig, report, error) || !error.empty())
        {
            std::printf("snapshot error: %s\n", error.c_str());
            return Fail("SQLite 数据库快照失败");
        }
        if (!report.fileOutput.empty() || report.databaseOutput.empty() ||
            !fs::exists(fs::u8path(report.databaseOutput)))
        {
            return Fail("SQLite 数据库快照输出不符合预期");
        }
        for (const std::string& warning : report.warnings)
        {
            if (warning.find("部分索引") != std::string::npos ||
                warning.find("表达式索引") != std::string::npos)
            {
                return Fail("普通表索引被错误告警：" + warning);
            }
        }
        const fs::path firstSnapshot = fs::u8path(report.databaseOutput);
        if (!fs::exists(firstSnapshot) || fs::file_size(firstSnapshot) == 0)
        {
            return Fail("SQLite 快照文件为空");
        }

        {
            Sql::SQLite::Connection snapshot(false);
            if (!Open(snapshot, firstSnapshot))
            {
                return Fail("无法打开 SQLite 快照");
            }
            if (Scalar(snapshot, "SELECT COUNT(*) FROM items;") != "3" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM child;") != "3")
            {
                return Fail("SQLite 快照行数不正确");
            }
            if (Scalar(snapshot, "SELECT hex(payload) FROM items WHERE id = 1;") != "00FF10" ||
                Scalar(snapshot, "SELECT name FROM items WHERE id = 2;") != "O'Brien" ||
                Scalar(snapshot, "SELECT name FROM items WHERE id = 3;") != "中文" ||
                Scalar(snapshot, "SELECT active FROM items WHERE id = 2;") != "0" ||
                !Scalar(snapshot, "SELECT note FROM items WHERE id = 2;").empty())
            {
                return Fail("SQLite 快照数据内容不正确");
            }
            if (Scalar(snapshot, "SELECT COUNT(*) FROM item_names;") != "3" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger' "
                                 "AND name = 'trg_items_after_insert';") != "1" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' "
                                 "AND tbl_name = 'items' AND name LIKE 'dbpool_ix_%';") != "2")
            {
                return Fail("SQLite 快照视图、触发器或索引缺失");
            }
            if (!Exec(snapshot, "INSERT INTO items(name) VALUES ('after');") ||
                Scalar(snapshot, "SELECT id FROM items WHERE name = 'after';") != "4" ||
                Scalar(snapshot, "SELECT note FROM items WHERE name = 'after';") != "created" ||
                Scalar(snapshot, "SELECT price FROM items WHERE name = 'after';") != "1.25" ||
                Scalar(snapshot, "SELECT active FROM items WHERE name = 'after';") != "1")
            {
                return Fail("SQLite 快照未保留自增或触发器行为");
            }
        }

        Sql::DbPoolBackupReport second;
        if (!component.Backup(source, backupConfig, second, error) || second.databaseOutput.empty())
        {
            return Fail("第二次 SQLite 数据库快照失败");
        }
        Sql::DbPoolBackupReport third;
        if (!component.Backup(source, backupConfig, third, error) || third.databaseOutput.empty())
        {
            return Fail("第三次 SQLite 数据库快照失败");
        }
        if (CountSnapshotFiles(targetDirectory) != 2 || fs::exists(firstSnapshot) ||
            !fs::exists(fs::u8path(second.databaseOutput)) || !fs::exists(fs::u8path(third.databaseOutput)))
        {
            return Fail("SQLite 数据库快照保留策略不正确");
        }

        backupConfig.mode = Sql::DbPoolBackupMode::Both;
        backupConfig.backupDirectory = fileDirectory.u8string();
        backupConfig.maxBackups = 2;
        Sql::DbPoolBackupReport both;
        if (!component.Backup(source, backupConfig, both, error) || both.fileOutput.empty() ||
            both.databaseOutput.empty() || !fs::exists(fs::u8path(both.fileOutput)) ||
            !fs::exists(fs::u8path(both.databaseOutput)))
        {
            return Fail("SQLite 文件 + 数据库双模式备份失败");
        }
        const std::string fileContent = ReadHead(fs::u8path(both.fileOutput));
        if (fileContent.empty())
        {
            return Fail("SQLite 双模式文件备份为空");
        }

        Sql::SQLite::Config samePlaceTarget;
        samePlaceTarget.path = sourcePath.parent_path().u8string();
        Sql::DbPoolBackupConfig invalidConfig = backupConfig;
        invalidConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        invalidConfig.targetConnectionConfig = samePlaceTarget;
        Sql::DbPoolBackupReport invalidReport;
        if (component.Backup(source, invalidConfig, invalidReport, error) ||
            error.find("同一服务器") == std::string::npos)
        {
            return Fail("SQLite 源与目标位于同一存储时未被拒绝");
        }

        Sql::DbPool& policyPool = Sql::DbPool::Instance();
        Sql::SQLite::Config policyTarget;
        policyTarget.path = (base / "policy_count").u8string();
        Sql::DbPoolBackupConfig policyConfig;
        policyConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        policyConfig.targetDatabaseType = "sqlite";
        policyConfig.targetConnectionConfig = policyTarget;
        policyConfig.maxBackups = 0;
        policyPool.SetSnapshotMaxCount(1);
        policyPool.SetSnapshotRetentionSeconds(0);
        Sql::DbPoolBackupReport policyFirst;
        Sql::DbPoolBackupReport policySecond;
        if (!component.Backup(source, policyConfig, policyFirst, error) || policyFirst.databaseOutput.empty() ||
            !component.Backup(source, policyConfig, policySecond, error) || policySecond.databaseOutput.empty())
        {
            return Fail("快照数量上限测试备份失败");
        }
        if (CountSnapshotFiles(base / "policy_count") != 1 || fs::exists(fs::u8path(policyFirst.databaseOutput)) ||
            !fs::exists(fs::u8path(policySecond.databaseOutput)))
        {
            return Fail("SetSnapshotMaxCount 未按上限清理历史快照");
        }

        policyPool.SetSnapshotMaxCount(0);
        policyPool.SetSnapshotRetentionSeconds(3600);
        policyTarget.path = (base / "policy_age").u8string();
        policyConfig.targetConnectionConfig = policyTarget;
        Sql::DbPoolBackupReport ageFirst;
        Sql::DbPoolBackupReport ageSecond;
        if (!component.Backup(source, policyConfig, ageFirst, error) || ageFirst.databaseOutput.empty())
        {
            return Fail("快照保留时长测试首次备份失败");
        }
        const fs::path ageDirectory = base / "policy_age";
        const std::string targetName = fs::u8path(ageFirst.databaseOutput).stem().u8string();
        const std::string prefix = SnapshotPrefixFromTarget(targetName);
        if (prefix.empty())
        {
            return Fail("无法推导快照名称前缀");
        }
        const fs::path expiredSnapshot = ageDirectory / fs::u8path(prefix + "20000101_000000_000.sqlite");
        {
            std::ofstream marker(expiredSnapshot, std::ios::binary | std::ios::trunc);
            if (!marker)
            {
                return Fail("无法创建过期快照测试文件");
            }
        }
        if (!component.Backup(source, policyConfig, ageSecond, error) || ageSecond.databaseOutput.empty())
        {
            return Fail("快照保留时长测试第二次备份失败");
        }
        if (fs::exists(expiredSnapshot) || CountSnapshotFiles(ageDirectory) != 2 ||
            !fs::exists(fs::u8path(ageSecond.databaseOutput)))
        {
            return Fail("SetSnapshotRetentionSeconds 未清理过期历史快照或误删本次快照");
        }
        policyPool.SetSnapshotMaxCount(0);
        policyPool.SetSnapshotRetentionSeconds(0);
    }

    {
        Sql::SQLite::Config poolSourceConfig;
        poolSourceConfig.path = sourcePath.u8string();
        Sql::SQLite::Config statusTargetConfig;
        statusTargetConfig.path = (base / "status_snapshots").u8string();
        Sql::DbPoolConfig poolConfig;
        poolConfig.initSize = 1;
        poolConfig.backup.enabled = false;
        Sql::DbPool& pool = Sql::DbPool::Instance();
        if (pool.init<Sql::SQLite::Connection>(poolConfig, poolSourceConfig) != Sql::DbPoolResult::Success)
        {
            return Fail("无法初始化用于备份状态的 SQLite 连接池");
        }

        Sql::DbPoolBackupConfig invalidConfig;
        invalidConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        if (pool.StartBackup(invalidConfig) != Sql::DbPoolResult::InvalidParam)
        {
            (void)pool.shutdown();
            return Fail("数据库快照缺少目标配置时未返回 InvalidParam");
        }

        Sql::DbPoolBackupConfig statusConfig;
        statusConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        statusConfig.targetDatabaseType = "sqlite";
        statusConfig.targetConnectionConfig = statusTargetConfig;
        statusConfig.intervalSeconds = 3600;
        statusConfig.maxBackups = 2;
        if (pool.StartBackup(statusConfig) != Sql::DbPoolResult::Success)
        {
            (void)pool.shutdown();
            return Fail("连接池数据库快照任务启动失败");
        }

        Sql::DbPoolBackupStatus status;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline)
        {
            status = pool.GetBackupStatus();
            if (status.lastSucceeded || !status.lastError.empty())
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (!status.lastSucceeded || !status.lastError.empty() || status.component != "sqlite" ||
            status.lastDatabaseOutput.empty() || status.lastBackupOutput != status.lastDatabaseOutput ||
            !status.lastFileOutput.empty() || status.lastWarnings.size() != 0 ||
            !fs::exists(fs::u8path(status.lastDatabaseOutput)))
        {
            (void)pool.shutdown();
            return Fail("DbPool 备份状态未正确记录数据库快照输出");
        }
        const std::string firstOutput = status.lastDatabaseOutput;
        pool.SetSnapshotIntervalSeconds(1);
        std::string secondOutput;
        const auto intervalDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        while (std::chrono::steady_clock::now() < intervalDeadline)
        {
            const Sql::DbPoolBackupStatus latest = pool.GetBackupStatus();
            if (latest.lastSucceeded && latest.lastDatabaseOutput != firstOutput)
            {
                secondOutput = latest.lastDatabaseOutput;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        pool.SetSnapshotIntervalSeconds(0);
        if (secondOutput.empty() || !fs::exists(fs::u8path(secondOutput)))
        {
            std::printf("snapshot interval error: %s\n", pool.GetBackupStatus().lastError.c_str());
            (void)pool.shutdown();
            return Fail("SetSnapshotIntervalSeconds 未按新间隔自动保存快照");
        }
        if (pool.StopBackup() != Sql::DbPoolResult::Success || pool.GetBackupStatus().running)
        {
            (void)pool.shutdown();
            return Fail("DbPool 数据库快照任务停止失败");
        }
        (void)pool.shutdown();
    }

    fs::remove_all(base, cleanupError);
    std::printf("dbpool sqlite snapshot smoke test passed\n");
    return 0;
}
