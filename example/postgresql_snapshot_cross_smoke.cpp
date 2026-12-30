/// @file        postgresql_snapshot_cross_smoke.cpp
/// @brief       SQLite <-> PostgreSQL 跨引擎数据库快照冒烟测试（需真实临时 PostgreSQL）
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "PostgreSQL_Backup.h"
#include "PostgreSQL_Connection.h"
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
        std::printf("dbpool postgresql snapshot cross test FAILED: %s\n", what.c_str());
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

    Sql::PostgreSQL::Config ParsePostgreSqlConfig(const std::string& database)
    {
        Sql::PostgreSQL::Config config;
        const std::string host = GetEnvironment("DBPOOL_SNAPSHOT_POSTGRES_HOST");
        if (!host.empty())
        {
            config.host = host;
        }
        const std::string port = GetEnvironment("DBPOOL_SNAPSHOT_POSTGRES_PORT");
        if (!port.empty())
        {
            config.port = static_cast<unsigned short>(std::stoul(port));
        }
        config.user = GetEnvironment("DBPOOL_SNAPSHOT_POSTGRES_USER");
        config.password = GetEnvironment("DBPOOL_SNAPSHOT_POSTGRES_PASSWORD");
        config.database = database;
        config.sslMode = "disable";
        return config;
    }

    std::string Quote(const std::string& identifier)
    {
        std::string quoted = "\"";
        for (const char ch : identifier)
        {
            quoted += ch == '"' ? "\"\"" : std::string(1, ch);
        }
        quoted += "\"";
        return quoted;
    }

    bool DropPostgreSqlDatabase(const Sql::PostgreSQL::Config& adminConfig, const std::string& name,
                                Sql::PostgreSQL::Connection& admin)
    {
        if (!admin.Connect(adminConfig))
        {
            return false;
        }
        (void)admin.Query("SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname = '" + name +
                          "' AND pid <> pg_backend_pid();");
        return admin.Query("DROP DATABASE IF EXISTS " + Quote(name) + ";").ok;
    }
} // namespace

int main()
{
    if (GetEnvironment("DBPOOL_SNAPSHOT_POSTGRES_REAL_TEST") != "1")
    {
        std::printf("dbpool postgresql snapshot cross test skipped "
                    "(set DBPOOL_SNAPSHOT_POSTGRES_REAL_TEST=1)\n");
        return 0;
    }

    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path base = fs::current_path() / ("dbpool_postgresql_snapshot_cross_" + std::to_string(suffix));
    const fs::path sqliteSourcePath = base / "sqlite_source" / "source.db";
    const fs::path sqliteTargetDirectory = base / "sqlite_target";
    const std::string postgresSourceDatabase = "dbpool_src_" + std::to_string(suffix % 1000000000);
    const std::string targetPortText = GetEnvironment("DBPOOL_SNAPSHOT_POSTGRES_TARGET_PORT");
    std::error_code cleanupError;
    fs::remove_all(base, cleanupError);
    if (!fs::create_directories(sqliteSourcePath.parent_path(), cleanupError) && cleanupError)
    {
        return Fail("无法创建测试目录");
    }

    Sql::PostgreSQL::Config postgresAdmin = ParsePostgreSqlConfig("postgres");
    Sql::PostgreSQL::Connection adminConnection(false);
    if (!adminConnection.Connect(postgresAdmin))
    {
        return Fail("无法连接 PostgreSQL 测试服务器");
    }
    if (!Exec(adminConnection, "DROP DATABASE IF EXISTS " + Quote(postgresSourceDatabase) + ";") ||
        !Exec(adminConnection, "CREATE DATABASE " + Quote(postgresSourceDatabase) + " ENCODING 'UTF8';"))
    {
        return Fail("无法创建 PostgreSQL 源数据库");
    }

    const auto dropPostgresSource = [&]()
    {
        (void)DropPostgreSqlDatabase(postgresAdmin, postgresSourceDatabase, adminConnection);
    };
    const auto dropPostgresSnapshot = [&](const std::string& name)
    {
        (void)DropPostgreSqlDatabase(postgresAdmin, name, adminConnection);
    };

    {
        Sql::SQLite::Connection source(false);
        Sql::SQLite::Config sourceConfig;
        sourceConfig.path = sqliteSourcePath.u8string();
        if (!source.Connect(sourceConfig))
        {
            dropPostgresSource();
            return Fail("无法打开 SQLite 源数据库");
        }
        if (!Exec(source,
                  "CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                  "name VARCHAR(50) NOT NULL UNIQUE, note TEXT, price DECIMAL(10,2) DEFAULT 1.25, "
                  "payload BLOB, active BOOLEAN NOT NULL DEFAULT 1, "
                  "created_at DATETIME DEFAULT CURRENT_TIMESTAMP);") ||
            !Exec(source,
                  "CREATE TABLE child (a INTEGER NOT NULL, b VARCHAR(20) NOT NULL, value REAL, "
                  "PRIMARY KEY (a, b));") ||
            !Exec(source, "CREATE INDEX idx_items_created ON items(created_at);") ||
            !Exec(source, "CREATE VIEW item_names AS SELECT id, name FROM items WHERE name <> 'hidden';") ||
            !Exec(source,
                  "INSERT INTO items(id, name, note, price, payload, active) VALUES "
                  "(1, 'alpha', 'first', 12.50, X'00FF10', 1), "
                  "(2, 'O''Brien', NULL, NULL, X'', 0), "
                  "(3, '中文', 'x', 0.00, NULL, 1);") ||
            !Exec(source, "INSERT INTO child(a, b, value) VALUES (1, 'one', 1.5), (1, 'two', NULL);") ||
            !Exec(source,
                  "CREATE TRIGGER trg_items_after_insert AFTER INSERT ON items "
                  "BEGIN UPDATE items SET note = COALESCE(note, 'created') WHERE id = NEW.id; END;"))
        {
            dropPostgresSource();
            return Fail("无法准备 SQLite 源数据");
        }

        Sql::SQLite::SQLiteBackupComponent component;
        Sql::DbPoolBackupSource backupSource;
        std::string error;
        if (!component.ResolveSource(std::any(sourceConfig), backupSource, error))
        {
            dropPostgresSource();
            return Fail("SQLite 快照源解析失败");
        }
        Sql::PostgreSQL::Config targetConfig = postgresAdmin;
        Sql::DbPoolBackupConfig backupConfig;
        backupConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        backupConfig.targetDatabaseType = "postgresql";
        backupConfig.targetConnectionConfig = targetConfig;
        backupConfig.maxBackups = 1;
        Sql::DbPoolBackupReport report;
        if (!component.Backup(backupSource, backupConfig, report, error) || report.databaseOutput.empty())
        {
            std::printf("SQLite -> PostgreSQL error: %s\n", error.c_str());
            dropPostgresSource();
            return Fail("SQLite -> PostgreSQL 快照失败");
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
            dropPostgresSnapshot(report.databaseOutput);
            dropPostgresSource();
            return Fail("SQLite -> PostgreSQL 未在状态中告警跳过的视图/触发器");
        }
        {
            Sql::PostgreSQL::Config target = postgresAdmin;
            target.database = report.databaseOutput;
            Sql::PostgreSQL::Connection snapshot(false);
            if (!snapshot.Connect(target))
            {
                dropPostgresSnapshot(report.databaseOutput);
                dropPostgresSource();
                return Fail("无法连接 SQLite -> PostgreSQL 快照数据库");
            }
            const Sql::QueryResult insert =
                snapshot.Query("INSERT INTO items(name) VALUES ('after') RETURNING id, active, price;");
            const std::string itemCount = Scalar(snapshot, "SELECT COUNT(*) FROM items;");
            const std::string childCount = Scalar(snapshot, "SELECT COUNT(*) FROM child;");
            const std::string payloadHex = Scalar(snapshot, "SELECT encode(payload, 'hex') FROM items WHERE id = 1;");
            const std::string secondName = Scalar(snapshot, "SELECT name FROM items WHERE id = 2;");
            const std::string thirdName = Scalar(snapshot, "SELECT name FROM items WHERE id = 3;");
            const std::string secondActive = Scalar(snapshot, "SELECT active::text FROM items WHERE id = 2;");
            const std::string viewCount = Scalar(
                snapshot, "SELECT COUNT(*) FROM information_schema.views WHERE table_schema = 'public';");
            const std::string indexCount = Scalar(
                snapshot, "SELECT COUNT(*) FROM pg_indexes WHERE schemaname = 'public' "
                          "AND indexname LIKE 'dbpool_ix_%';");
            if (!insert.ok || insert.data.rows.size() != 1 || itemCount != "4" || childCount != "2" ||
                payloadHex != "00ff10" || secondName != "O'Brien" || thirdName != "中文" ||
                secondActive != "false" || viewCount != "0" || indexCount != "1")
            {
                std::printf("PG target: insert_ok=%d rows=%zu insert_error=%s items=%s child=%s payload=%s "
                            "name2=%s name3=%s active2=%s views=%s indexes=%s\n",
                            insert.ok ? 1 : 0, insert.data.rows.size(), insert.error.c_str(), itemCount.c_str(),
                            childCount.c_str(), payloadHex.c_str(), secondName.c_str(), thirdName.c_str(),
                            secondActive.c_str(), viewCount.c_str(), indexCount.c_str());
                dropPostgresSnapshot(report.databaseOutput);
                dropPostgresSource();
                return Fail("SQLite -> PostgreSQL 快照内容不正确");
            }
        }
        dropPostgresSnapshot(report.databaseOutput);
    }

    {
        Sql::PostgreSQL::Config sourceConfig = postgresAdmin;
        sourceConfig.database = postgresSourceDatabase;
        Sql::PostgreSQL::Connection source(false);
        if (!source.Connect(sourceConfig))
        {
            dropPostgresSource();
            return Fail("无法连接 PostgreSQL 源数据库");
        }
        if (!Exec(source,
                  "CREATE TABLE users (id BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY, "
                  "name VARCHAR(50) NOT NULL, email VARCHAR(100) UNIQUE, payload BYTEA, "
                  "price NUMERIC(10,2) DEFAULT 1.25, active BOOLEAN NOT NULL DEFAULT true, "
                  "created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP);") ||
            !Exec(source, "CREATE INDEX idx_users_name ON users(name);") ||
            !Exec(source, "CREATE VIEW user_names AS SELECT id, name FROM users;") ||
            !Exec(source,
                  "CREATE FUNCTION plus_one(x integer) RETURNS integer LANGUAGE sql AS 'SELECT x + 1';") ||
            !Exec(source,
                  "CREATE FUNCTION trg_users_before_insert() RETURNS trigger LANGUAGE plpgsql AS "
                  "'BEGIN NEW.price := COALESCE(NEW.price, 2.50); RETURN NEW; END';") ||
            !Exec(source,
                  "CREATE TRIGGER trg_users_before_insert BEFORE INSERT ON users FOR EACH ROW "
                  "EXECUTE FUNCTION trg_users_before_insert();") ||
            !Exec(source,
                  "INSERT INTO users(id, name, email, payload, price, active) VALUES "
                  "(1, 'alpha', 'a@example.test', decode('00FF10', 'hex'), 12.50, true), "
                  "(2, 'O''Brien', 'b@example.test', decode('', 'hex'), NULL, false);"))
        {
            dropPostgresSource();
            return Fail("无法准备 PostgreSQL 源数据");
        }

        Sql::PostgreSQL::PostgreSQLBackupComponent component;
        Sql::DbPoolBackupSource backupSource;
        std::string error;
        if (!component.ResolveSource(std::any(sourceConfig), backupSource, error))
        {
            dropPostgresSource();
            return Fail("PostgreSQL 快照源解析失败");
        }

        Sql::PostgreSQL::Config sameServerTarget = postgresAdmin;
        Sql::DbPoolBackupConfig sameServerConfig;
        sameServerConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
        sameServerConfig.targetDatabaseType = "postgresql";
        sameServerConfig.targetConnectionConfig = sameServerTarget;
        Sql::DbPoolBackupReport rejected;
        if (component.Backup(backupSource, sameServerConfig, rejected, error) ||
            error.find("同一服务器") == std::string::npos)
        {
            dropPostgresSource();
            return Fail("PostgreSQL 源与目标为同一服务器时未被拒绝");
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
            std::printf("PostgreSQL -> SQLite error: %s\n", error.c_str());
            dropPostgresSource();
            return Fail("PostgreSQL -> SQLite 快照失败");
        }
        bool warnedView = false;
        bool warnedFunction = false;
        bool warnedTrigger = false;
        for (const std::string& warning : report.warnings)
        {
            warnedView = warnedView || warning.find("视图") != std::string::npos;
            warnedFunction = warnedFunction || warning.find("函数") != std::string::npos;
            warnedTrigger = warnedTrigger || warning.find("触发器") != std::string::npos;
        }
        if (!warnedView || !warnedFunction || !warnedTrigger)
        {
            dropPostgresSource();
            return Fail("PostgreSQL -> SQLite 未在状态中告警跳过的视图/函数/触发器");
        }
        {
            Sql::SQLite::Connection snapshot(false);
            Sql::SQLite::Config snapshotConfig;
            snapshotConfig.path = report.databaseOutput;
            if (!snapshot.Connect(snapshotConfig))
            {
                dropPostgresSource();
                return Fail("无法打开 PostgreSQL -> SQLite 快照文件");
            }
            if (Scalar(snapshot, "SELECT COUNT(*) FROM public__users;") != "2" ||
                Scalar(snapshot, "SELECT hex(payload) FROM public__users WHERE id = 1;") != "00FF10" ||
                Scalar(snapshot, "SELECT name FROM public__users WHERE id = 2;") != "O'Brien" ||
                Scalar(snapshot, "SELECT active FROM public__users WHERE id = 2;") != "0" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'view';") != "0" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger';") != "0" ||
                Scalar(snapshot, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' AND name LIKE 'dbpool_ix_%';") !=
                    "1")
            {
                dropPostgresSource();
                return Fail("PostgreSQL -> SQLite 快照内容不正确");
            }
        }

        if (!targetPortText.empty())
        {
            Sql::PostgreSQL::Config target = postgresAdmin;
            target.port = static_cast<unsigned short>(std::stoul(targetPortText));
            Sql::DbPoolBackupConfig sameEngineConfig;
            sameEngineConfig.mode = Sql::DbPoolBackupMode::DatabaseOnly;
            sameEngineConfig.targetDatabaseType = "postgresql";
            sameEngineConfig.targetConnectionConfig = target;
            sameEngineConfig.maxBackups = 1;
            Sql::DbPoolBackupReport sameEngineReport;
            if (!component.Backup(backupSource, sameEngineConfig, sameEngineReport, error) ||
                sameEngineReport.databaseOutput.empty())
            {
                std::printf("PostgreSQL same-engine error: %s\n", error.c_str());
                dropPostgresSource();
                return Fail("PostgreSQL 同引擎独立服务器快照失败");
            }
            const std::string targetDatabase = sameEngineReport.databaseOutput;
            const auto dropTargetSnapshot = [&]()
            {
                Sql::PostgreSQL::Config adminTarget = postgresAdmin;
                adminTarget.port = target.port;
                Sql::PostgreSQL::Connection admin(false);
                if (admin.Connect(adminTarget))
                {
                    (void)admin.Query("SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname = '" +
                                      targetDatabase + "' AND pid <> pg_backend_pid();");
                    (void)admin.Query("DROP DATABASE IF EXISTS " + Quote(targetDatabase) + ";");
                }
            };
            {
                Sql::PostgreSQL::Config snapshotConfig = target;
                snapshotConfig.database = targetDatabase;
                Sql::PostgreSQL::Connection snapshot(false);
                if (!snapshot.Connect(snapshotConfig))
                {
                    dropTargetSnapshot();
                    dropPostgresSource();
                    return Fail("无法连接 PostgreSQL 同引擎快照数据库");
                }
                const Sql::QueryResult insert =
                    snapshot.Query("INSERT INTO users(name, email, price) "
                                   "VALUES ('gamma', 'c@example.test', NULL) RETURNING id;");
                const std::string insertedId =
                    !insert.data.rows.empty() && !insert.data.rows[0].empty() && insert.data.rows[0][0].has_value()
                        ? *insert.data.rows[0][0]
                        : std::string();
                if (!insert.ok || insertedId != "3" ||
                    Scalar(snapshot, "SELECT COUNT(*) FROM users;") != "3" ||
                    Scalar(snapshot, "SELECT COUNT(*) FROM user_names;") != "3" ||
                    Scalar(snapshot, "SELECT plus_one(41);") != "42" ||
                    Scalar(snapshot, "SELECT COUNT(*) FROM pg_trigger WHERE NOT tgisinternal AND tgname = "
                                     "'trg_users_before_insert';") != "1" ||
                    Scalar(snapshot, "SELECT price::text FROM users WHERE id = 3;") != "2.50")
                {
                    std::printf("PG same-engine target: insert_ok=%d id=%s error=%s users=%s view=%s func=%s "
                                "triggers=%s price=%s\n",
                                insert.ok ? 1 : 0, insertedId.c_str(), insert.error.c_str(),
                                Scalar(snapshot, "SELECT COUNT(*) FROM users;").c_str(),
                                Scalar(snapshot, "SELECT COUNT(*) FROM user_names;").c_str(),
                                Scalar(snapshot, "SELECT plus_one(41);").c_str(),
                                Scalar(snapshot, "SELECT COUNT(*) FROM pg_trigger WHERE NOT tgisinternal AND "
                                                 "tgname = 'trg_users_before_insert';").c_str(),
                                Scalar(snapshot, "SELECT price::text FROM users WHERE id = 3;").c_str());
                    dropTargetSnapshot();
                    dropPostgresSource();
                    return Fail("PostgreSQL 同引擎快照内容不正确");
                }
            }
            dropTargetSnapshot();
        }
    }

    dropPostgresSource();
    fs::remove_all(base, cleanupError);
    std::printf("dbpool postgresql snapshot cross test passed\n");
    return 0;
}
