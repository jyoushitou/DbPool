/// @file        mysql_snapshot_cross_smoke.cpp
/// @brief       SQLite <-> MySQL 跨引擎数据库快照冒烟测试（需真实临时 MySQL）
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "MySQL_Backup.h"
#include "MySQL_Connection.h"
#include "SQLite_Backup.h"
#include "SQLite_Connection.h"

#include <any>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

namespace
{
    namespace fs = std::filesystem;

    int Fail(const std::string& what)
    {
        std::printf("dbpool mysql snapshot cross test FAILED: %s\n", what.c_str());
        return 1;
    }

    std::string GetEnvironment(const char* name)
    {
        const char* value = std::getenv(name);
        return value != nullptr ? std::string(value) : std::string();
    }

    bool Exec(Sql::Connection& connection, const std::string& sql)
    {
        const Sql::QueryResult result = connection.Query(sql);
        if (!result.ok)
        {
            std::printf("SQL failed: %s\n  %s\n", result.error.c_str(), sql.c_str());
        }
        return result.ok;
    }

    bool ExecSqlite(Sql::Connection& connection, const std::string& sql)
    {
        return Exec(connection, sql);
    }

    std::string Scalar(Sql::Connection& connection, const std::string& sql)
    {
        const Sql::QueryResult result = connection.Query(sql);
        if (!result.ok || result.data.rows.empty() || result.data.rows[0].empty() ||
            !result.data.rows[0][0].has_value())
        {
            return {};
        }
        return *result.data.rows[0][0];
    }

    Sql::MySQL::Config ParseMySqlConfig(const std::string& database)
    {
        Sql::MySQL::Config config;
        const std::string host = GetEnvironment("DBPOOL_SNAPSHOT_MYSQL_HOST");
        if (!host.empty())
        {
            config.host = host;
        }
        const std::string port = GetEnvironment("DBPOOL_SNAPSHOT_MYSQL_PORT");
        if (!port.empty())
        {
            config.port = static_cast<unsigned short>(std::stoul(port));
        }
        config.user = GetEnvironment("DBPOOL_SNAPSHOT_MYSQL_USER");
        config.password = GetEnvironment("DBPOOL_SNAPSHOT_MYSQL_PASSWORD");
        config.database = database;
        return config;
    }
} // namespace

int main()
{
    if (GetEnvironment("DBPOOL_SNAPSHOT_MYSQL_REAL_TEST") != "1")
    {
        std::printf("dbpool mysql snapshot cross test skipped (set DBPOOL_SNAPSHOT_MYSQL_REAL_TEST=1)\n");
        return 0;
    }

    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path base = fs::current_path() / ("dbpool_mysql_snapshot_cross_" + std::to_string(suffix));
    const fs::path sqliteSourcePath = base / "sqlite_source" / "source.db";
    const fs::path sqliteTargetDirectory = base / "sqlite_target";
    const std::string mysqlSourceDatabase = "dbpool_src_" + std::to_string(suffix % 1000000000);
    const std::string targetPortText = GetEnvironment("DBPOOL_SNAPSHOT_MYSQL_TARGET_PORT");
    std::error_code cleanupError;
    fs::remove_all(base, cleanupError);
    if (!fs::create_directories(sqliteSourcePath.parent_path(), cleanupError) && cleanupError)
    {
        return Fail("无法创建测试目录");
    }

    Sql::MySQL::Config mysqlAdmin = ParseMySqlConfig("");
    {
        Sql::MySQL::Connection admin(false);
        if (!admin.Connect(mysqlAdmin))
        {
            return Fail("无法连接 MySQL 测试服务器");
        }
        if (!Exec(admin, "DROP DATABASE IF EXISTS `" + mysqlSourceDatabase + "`;") ||
            !Exec(admin, "CREATE DATABASE `" + mysqlSourceDatabase + "` CHARACTER SET utf8mb4;"))
        {
            return Fail("无法创建 MySQL 源数据库");
        }
    }

    const auto dropMySqlSource = [&]()
    {
        Sql::MySQL::Connection admin(false);
        if (admin.Connect(mysqlAdmin))
        {
            (void)Exec(admin, "DROP DATABASE IF EXISTS `" + mysqlSourceDatabase + "`;");
        }
    };

    {
        Sql::SQLite::Connection source(false);
        Sql::SQLite::Config sourceConfig;
        sourceConfig.path = sqliteSourcePath.u8string();
        if (!source.Connect(sourceConfig))
        {
            dropMySqlSource();
            return Fail("无法打开 SQLite 源数据库");
        }
        if (!ExecSqlite(source,
                        "CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                        "name VARCHAR(50) NOT NULL UNIQUE, note TEXT, price DECIMAL(10,2) DEFAULT 1.25, "
                        "payload BLOB, active BOOLEAN NOT NULL DEFAULT 1, "
                        "created_at DATETIME DEFAULT CURRENT_TIMESTAMP);") ||
            !ExecSqlite(source,
                        "CREATE TABLE child (a INTEGER NOT NULL, b VARCHAR(20) NOT NULL, value REAL, "
                        "PRIMARY KEY (a, b));") ||
            !ExecSqlite(source, "CREATE INDEX idx_items_created ON items(created_at);") ||
            !ExecSqlite(source,
                        "CREATE VIEW item_names AS SELECT id, name FROM items WHERE name <> 'hidden';") ||
            !ExecSqlite(source,
                        "INSERT INTO items(id, name, note, price, payload, active) VALUES "
                        "(1, 'alpha', 'first', 12.50, X'00FF10', 1), "
                        "(2, 'O''Brien', NULL, NULL, X'', 0), "
                        "(3, '中文', 'x', 0.00, NULL, 1);") ||
            !ExecSqlite(source, "INSERT INTO child(a, b, value) VALUES (1, 'one', 1.5), (1, 'two', NULL);") ||
            !ExecSqlite(source,
                        "CREATE TRIGGER trg_items_after_insert AFTER INSERT ON items "
                        "BEGIN UPDATE items SET note = COALESCE(note, 'created') WHERE id = NEW.id; END;"))
        {
            dropMySqlSource();
            return Fail("无法准备 SQLite 源数据");
        }

        Sql::SQLite::SQLiteBackupComponent component;
        Sql::DbPoolBackupSource backupSource;
        std::string error;
        if (!component.ResolveSource(std::any(sourceConfig), backupSource, error))
        {
            dropMySqlSource();
            return Fail("SQLite 快照源解析失败");
        }
        Sql::MySQL::Config targetConfig = mysqlAdmin;
        Sql::DbPoolBackupConfig backupConfig;
        backupConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        backupConfig.targetDatabaseType = "mysql";
        backupConfig.targetConnectionConfig = targetConfig;
        backupConfig.maxBackups = 1;
        Sql::DbPoolBackupReport report;
        if (!component.Backup(backupSource, backupConfig, report, error) || report.databaseOutput.empty())
        {
            std::printf("SQLite -> MySQL error: %s\n", error.c_str());
            dropMySqlSource();
            return Fail("SQLite -> MySQL 快照失败");
        }
        bool warnedView = false;
        bool warnedTrigger = false;
        for (const std::string& warning : report.warnings)
        {
            warnedView = warnedView || warning.find("视图") != std::string::npos;
            warnedTrigger = warnedTrigger || warning.find("触发器") != std::string::npos;
        }
        if (!warnedView || !warnedTrigger)
        {
            dropMySqlSource();
            return Fail("SQLite -> MySQL 未在状态中告警跳过的视图/触发器");
        }
        {
            Sql::MySQL::Config target = mysqlAdmin;
            target.database = report.databaseOutput;
            Sql::MySQL::Connection snapshot(false);
            if (!snapshot.Connect(target))
            {
                dropMySqlSource();
                return Fail("无法连接 SQLite -> MySQL 快照数据库");
            }
            if (Scalar(snapshot, "SELECT COUNT(*) FROM items;") != "3" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM child;") != "2" ||
                Scalar(snapshot, "SELECT HEX(payload) FROM items WHERE id = 1;") != "00FF10" ||
                Scalar(snapshot, "SELECT name FROM items WHERE id = 2;") != "O'Brien" ||
                Scalar(snapshot, "SELECT name FROM items WHERE id = 3;") != "中文" ||
                Scalar(snapshot, "SELECT active FROM items WHERE id = 2;") != "0" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM information_schema.views WHERE table_schema = DATABASE();") !=
                    "0" ||
                Scalar(snapshot, "SELECT COUNT(DISTINCT index_name) FROM information_schema.statistics "
                                 "WHERE table_schema = DATABASE() AND table_name = 'items' AND index_name <> 'PRIMARY';") !=
                    "2")
            {
                dropMySqlSource();
                return Fail("SQLite -> MySQL 快照内容不正确");
            }
        }
        {
            Sql::MySQL::Connection admin(false);
            if (!admin.Connect(mysqlAdmin) ||
                !Exec(admin, "DROP DATABASE IF EXISTS `" + report.databaseOutput + "`;"))
            {
                dropMySqlSource();
                return Fail("无法清理 SQLite -> MySQL 快照数据库");
            }
        }
    }

    {
        Sql::MySQL::Config sourceConfig = mysqlAdmin;
        sourceConfig.database = mysqlSourceDatabase;
        Sql::MySQL::Connection source(false);
        if (!source.Connect(sourceConfig))
        {
            dropMySqlSource();
            return Fail("无法连接 MySQL 源数据库");
        }
        if (!Exec(source,
                  "CREATE TABLE users (id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY, "
                  "name VARCHAR(50) NOT NULL, email VARCHAR(100) UNIQUE, payload VARBINARY(16), "
                  "price DECIMAL(10,2) DEFAULT 1.25, active TINYINT(1) NOT NULL DEFAULT 1, "
                  "created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP) ENGINE=InnoDB;") ||
            !Exec(source, "CREATE INDEX idx_users_name ON users(name);") ||
            !Exec(source, "CREATE VIEW user_names AS SELECT id, name FROM users;") ||
            !Exec(source,
                  "CREATE FUNCTION plus_one(x INT) RETURNS INT DETERMINISTIC RETURN x + 1;") ||
            !Exec(source, "CREATE PROCEDURE count_users() SELECT COUNT(*) AS total FROM users;") ||
            !Exec(source,
                  "CREATE TRIGGER trg_users_before_insert BEFORE INSERT ON users FOR EACH ROW "
                  "SET NEW.price = COALESCE(NEW.price, 2.50);") ||
            !Exec(source,
                  "INSERT INTO users(id, name, email, payload, price, active) VALUES "
                  "(1, 'alpha', 'a@example.test', X'00FF10', 12.50, 1), "
                  "(2, 'O''Brien', 'b@example.test', X'', NULL, 0);"))
        {
            dropMySqlSource();
            return Fail("无法准备 MySQL 源数据");
        }

        Sql::MySQL::MySQLBackupComponent component;
        Sql::DbPoolBackupSource backupSource;
        std::string error;
        if (!component.ResolveSource(std::any(sourceConfig), backupSource, error))
        {
            dropMySqlSource();
            return Fail("MySQL 快照源解析失败");
        }

        Sql::MySQL::Config sameServerTarget = mysqlAdmin;
        Sql::DbPoolBackupConfig sameServerConfig;
        sameServerConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        sameServerConfig.targetDatabaseType = "mysql";
        sameServerConfig.targetConnectionConfig = sameServerTarget;
        Sql::DbPoolBackupReport rejected;
        if (component.Backup(backupSource, sameServerConfig, rejected, error) ||
            error.find("同一服务器") == std::string::npos)
        {
            dropMySqlSource();
            return Fail("MySQL 源与目标为同一服务器时未被拒绝");
        }

        Sql::SQLite::Config targetConfig;
        targetConfig.path = sqliteTargetDirectory.u8string();
        Sql::DbPoolBackupConfig backupConfig;
        backupConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        backupConfig.targetDatabaseType = "sqlite";
        backupConfig.targetConnectionConfig = targetConfig;
        backupConfig.maxBackups = 1;
        Sql::DbPoolBackupReport report;
        if (!component.Backup(backupSource, backupConfig, report, error) || report.databaseOutput.empty())
        {
            std::printf("MySQL -> SQLite error: %s\n", error.c_str());
            dropMySqlSource();
            return Fail("MySQL -> SQLite 快照失败");
        }
        bool warnedView = false;
        bool warnedTrigger = false;
        for (const std::string& warning : report.warnings)
        {
            warnedView = warnedView || warning.find("视图") != std::string::npos;
            warnedTrigger = warnedTrigger || warning.find("触发器") != std::string::npos;
        }
        if (!warnedView || !warnedTrigger)
        {
            dropMySqlSource();
            return Fail("MySQL -> SQLite 未在状态中告警跳过的视图/触发器");
        }
        {
            Sql::SQLite::Connection snapshot(false);
            Sql::SQLite::Config snapshotConfig;
            snapshotConfig.path = report.databaseOutput;
            if (!snapshot.Connect(snapshotConfig))
            {
                dropMySqlSource();
                return Fail("无法打开 MySQL -> SQLite 快照文件");
            }
            if (Scalar(snapshot, "SELECT COUNT(*) FROM users;") != "2" ||
                Scalar(snapshot, "SELECT hex(payload) FROM users WHERE id = 1;") != "00FF10" ||
                Scalar(snapshot, "SELECT name FROM users WHERE id = 2;") != "O'Brien" ||
                Scalar(snapshot, "SELECT active FROM users WHERE id = 2;") != "0" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'view';") != "0" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger';") != "0" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' AND name LIKE 'dbpool_ix_%';") !=
                    "1")
            {
                dropMySqlSource();
                return Fail("MySQL -> SQLite 快照内容不正确");
            }
        }

        if (!targetPortText.empty())
        {
            Sql::MySQL::Config target = mysqlAdmin;
            target.port = static_cast<unsigned short>(std::stoul(targetPortText));
            Sql::DbPoolBackupConfig sameEngineConfig;
            sameEngineConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
            sameEngineConfig.targetDatabaseType = "mysql";
            sameEngineConfig.targetConnectionConfig = target;
            sameEngineConfig.maxBackups = 1;
            Sql::DbPoolBackupReport sameEngineReport;
            if (!component.Backup(backupSource, sameEngineConfig, sameEngineReport, error) ||
                sameEngineReport.databaseOutput.empty())
            {
                std::printf("MySQL same-engine error: %s\n", error.c_str());
                dropMySqlSource();
                return Fail("MySQL 同引擎独立服务器快照失败");
            }
            const std::string targetDatabase = sameEngineReport.databaseOutput;
            Sql::MySQL::Config snapshotConfig = target;
            snapshotConfig.database = targetDatabase;
            {
                Sql::MySQL::Connection snapshot(false);
                const bool connected = snapshot.Connect(snapshotConfig);
                const std::string userCount =
                    connected ? Scalar(snapshot, "SELECT COUNT(*) FROM users;") : std::string();
                const std::string viewCount =
                    connected ? Scalar(snapshot, "SELECT COUNT(*) FROM user_names;") : std::string();
                const std::string functionValue =
                    connected ? Scalar(snapshot, "SELECT plus_one(41);") : std::string();
                const std::string routineCount = connected
                                                    ? Scalar(snapshot,
                                                             "SELECT COUNT(*) FROM information_schema.routines "
                                                             "WHERE routine_schema = DATABASE();")
                                                    : std::string();
                const std::string triggerCount = connected
                                                    ? Scalar(snapshot,
                                                             "SELECT COUNT(*) FROM information_schema.triggers "
                                                             "WHERE trigger_schema = DATABASE();")
                                                    : std::string();
                const Sql::QueryResult insert =
                    connected ? snapshot.Query("INSERT INTO users(name, email, price) VALUES "
                                               "('gamma', 'c@example.test', NULL);")
                              : Sql::QueryResult{};
                const std::string insertedMatch =
                    connected ? Scalar(snapshot, "SELECT COUNT(*) FROM users WHERE name = 'gamma' "
                                                  "AND id = 3 AND price = 2.50;")
                              : std::string();
                if (!connected || userCount != "2" || viewCount != "2" || functionValue != "42" ||
                    routineCount != "2" || triggerCount != "1" || !insert.ok || insertedMatch != "1")
                {
                    std::printf("MySQL same-engine target: users=%s view=%s function=%s routines=%s triggers=%s "
                                "insert_ok=%d insert_error=%s match=%s\n",
                                userCount.c_str(), viewCount.c_str(), functionValue.c_str(), routineCount.c_str(),
                                triggerCount.c_str(), insert.ok ? 1 : 0, insert.error.c_str(), insertedMatch.c_str());
                    Sql::MySQL::Connection targetAdmin(false);
                    if (targetAdmin.Connect(target))
                    {
                        (void)Exec(targetAdmin, "DROP DATABASE IF EXISTS `" + targetDatabase + "`;");
                    }
                    dropMySqlSource();
                    return Fail("MySQL 同引擎快照内容不正确");
                }
            }
            Sql::MySQL::Connection targetAdmin(false);
            if (!targetAdmin.Connect(target) ||
                !Exec(targetAdmin, "DROP DATABASE IF EXISTS `" + targetDatabase + "`;"))
            {
                dropMySqlSource();
                return Fail("无法清理 MySQL 同引擎目标快照");
            }
        }
    }

    dropMySqlSource();
    fs::remove_all(base, cleanupError);
    std::printf("dbpool mysql snapshot cross test passed\n");
    return 0;
}
