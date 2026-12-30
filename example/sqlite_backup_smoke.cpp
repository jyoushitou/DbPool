/// @file        sqlite_backup_smoke.cpp
/// @brief       通用备份接口的 SQLite 实现冒烟测试：默认关闭、定时备份、保留策略、异常状态与组件替换
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "SQLite_Backup.h"
#include "SQLite_Connection.h"

#include <any>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>

namespace
{
    namespace fs = std::filesystem;

    static_assert(std::is_base_of<Sql::DbPoolBackupBase, Sql::SQLite::SQLiteBackupComponent>::value,
                  "SQLiteBackupComponent must derive from Sql::DbPoolBackupBase");

    int Fail(const std::string& what)
    {
        std::printf("dbpool sqlite backup smoke test FAILED: %s\n", what.c_str());
        return 1;
    }

    bool CreateEmptyFile(const fs::path& path)
    {
        std::ofstream file(path, std::ios::binary);
        return file.good();
    }

    template <typename Predicate>
    bool WaitFor(Predicate predicate, std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (predicate())
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        return predicate();
    }

    std::size_t CountBackups(const fs::path& directory, const fs::path& databasePath)
    {
        const std::string prefix = databasePath.filename().u8string() + ".backup-";
        const std::string suffix = ".bak";
        std::size_t count = 0;
        std::error_code iterationError;
        for (fs::directory_iterator it(directory, iterationError), end; !iterationError && it != end;
             it.increment(iterationError))
        {
            std::error_code typeError;
            if (!it->is_regular_file(typeError))
            {
                continue;
            }
            const std::string name = it->path().filename().u8string();
            if (name.size() >= prefix.size() + suffix.size() && name.compare(0, prefix.size(), prefix) == 0 &&
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
            {
                ++count;
            }
        }
        return count;
    }

    bool HasRowCount(const std::string& databasePath, int expected)
    {
        Sql::SQLite::Connection connection(true);
        Sql::SQLite::Config config;
        config.path = databasePath;
        if (!connection.Connect(config))
        {
            return false;
        }
        Sql::QueryResult result = connection.Query("SELECT COUNT(*) FROM items;");
        if (!result.ok || result.data.rows.size() != 1 || result.data.rows[0].size() != 1 ||
            !result.data.rows[0][0].has_value())
        {
            return false;
        }
        try
        {
            return std::stoi(*result.data.rows[0][0]) == expected;
        }
        catch (...)
        {
            return false;
        }
    }

    class FakeBackupComponent final : public Sql::DbPoolBackupBase
    {
    public:
        FakeBackupComponent() : Sql::DbPoolBackupBase("fake")
        {
        }

        bool ResolveSource(const std::any&, Sql::DbPoolBackupSource& source, std::string&) override
        {
            source = Sql::DbPoolBackupSource{};
            source.type = Sql::DbPoolBackupSourceType::File;
            source.identifier = "fake-source";
            return true;
        }

        std::atomic<int> runs{0};

    protected:
        bool BackupToFile(const Sql::DbPoolBackupSource&, const std::string& destination,
                          std::string&) override
        {
            std::ofstream file(destination, std::ios::binary);
            file << "fake-backup";
            ++runs;
            return file.good();
        }
    };
} // namespace

int main()
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dbPath = fs::current_path() / ("dbpool_sqlite_backup_smoke_" + std::to_string(suffix) + ".db");
    const fs::path backupDir =
        fs::current_path() / ("dbpool_sqlite_backup_smoke_" + std::to_string(suffix) + "_backups");
    const fs::path autoBackupDir =
        fs::current_path() / ("dbpool_sqlite_backup_smoke_" + std::to_string(suffix) + "_auto_backups");
    const fs::path notADirectory =
        fs::current_path() / ("dbpool_sqlite_backup_smoke_" + std::to_string(suffix) + "_not_a_directory");
    std::error_code cleanupError;
    fs::remove(dbPath, cleanupError);
    fs::remove_all(backupDir, cleanupError);
    fs::remove_all(autoBackupDir, cleanupError);
    fs::remove(notADirectory, cleanupError);

    Sql::DbPoolBackupConfig defaults;
    if (defaults.enabled || defaults.intervalSeconds != 3600 || defaults.maxBackups != 10)
    {
        return Fail("unexpected SQLite backup default configuration");
    }
    Sql::SQLite::SQLiteBackupComponent declaredComponent;
    if (declaredComponent.Name() != "sqlite")
    {
        return Fail("SQLite backup component name is unexpected");
    }

    Sql::DbPoolConfig poolConfig;
    poolConfig.initSize = 1;
    poolConfig.maxSize = 1;
    poolConfig.idleTimeoutSeconds = 60;
    poolConfig.waitQueueMax = 4;

    Sql::SQLite::Config sqliteConfig;
    sqliteConfig.path = dbPath.u8string();

    Sql::DbPool& pool = Sql::DbPool::Instance();
    if (pool.StartBackup(Sql::DbPoolBackupConfig{}) != Sql::DbPoolResult::NotInitialized ||
        pool.IsBackupRunning())
    {
        return Fail("StartBackup() before init should report NotInitialized");
    }
    if (pool.init<Sql::SQLite::Connection>(poolConfig, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() failed");
    }

    if (pool.IsBackupRunning())
    {
        return Fail("SQLite backup should be disabled by default");
    }
    const Sql::DbPoolBackupStatus initialStatus = pool.GetBackupStatus();
    if (initialStatus.running || initialStatus.lastSucceeded || !initialStatus.lastError.empty() ||
        !initialStatus.lastBackupOutput.empty() || !initialStatus.component.empty())
    {
        return Fail("initial SQLite backup status is unexpected");
    }
    if (pool.StopBackup() != Sql::DbPoolResult::Success)
    {
        return Fail("StopBackup() on an inactive task should succeed");
    }

    std::shared_ptr<Sql::Connection> connection = pool.GetConnection();
    if (!connection ||
        !connection->QueryNoReturn("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT);") ||
        !connection->QueryNoReturn("INSERT INTO items (name) VALUES ('one');") ||
        !connection->QueryNoReturn("INSERT INTO items (name) VALUES ('two');"))
    {
        return Fail("creating SQLite backup test data failed");
    }
    pool.ReConnection(std::move(connection));

    if (!fs::create_directories(backupDir, cleanupError) && cleanupError)
    {
        return Fail("could not create SQLite backup directory");
    }
    const std::string sourceName = dbPath.filename().u8string();
    const fs::path oldBackup1 = backupDir / (sourceName + ".backup-20000101-000000-000.bak");
    const fs::path oldBackup2 = backupDir / (sourceName + ".backup-20000101-000001-000.bak");
    if (!CreateEmptyFile(oldBackup1) || !CreateEmptyFile(oldBackup2))
    {
        return Fail("could not create old SQLite backup fixtures");
    }

    Sql::DbPoolBackupConfig backupConfig;
    backupConfig.backupDirectory = backupDir.u8string();
    backupConfig.intervalSeconds = 2;
    backupConfig.maxBackups = 2;
    if (pool.StartBackup(backupConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("StartBackup() failed");
    }
    if (!pool.IsBackupRunning() || !pool.GetBackupStatus().running)
    {
        return Fail("SQLite backup task should be running after start");
    }
    if (pool.GetBackupStatus().component != "sqlite")
    {
        return Fail("SQLite backup component name is unexpected");
    }
    if (pool.StartBackup(backupConfig) != Sql::DbPoolResult::AlreadyInitialized)
    {
        return Fail("starting SQLite backup twice should report AlreadyInitialized");
    }

    const auto hasBackupResult = [&pool]()
    {
        const Sql::DbPoolBackupStatus status = pool.GetBackupStatus();
        return !status.lastBackupOutput.empty() || !status.lastError.empty();
    };
    if (!WaitFor(hasBackupResult, std::chrono::seconds(5)))
    {
        return Fail("first SQLite backup did not finish in time");
    }
    const Sql::DbPoolBackupStatus firstStatus = pool.GetBackupStatus();
    if (!firstStatus.lastSucceeded || !firstStatus.lastError.empty() || firstStatus.lastBackupOutput.empty())
    {
        std::printf("first SQLite backup error: %s\n", firstStatus.lastError.c_str());
        return Fail("first SQLite backup failed");
    }
    const fs::path firstBackup = fs::u8path(firstStatus.lastBackupOutput);
    if (!fs::exists(firstBackup) || !HasRowCount(firstStatus.lastBackupOutput, 2))
    {
        return Fail("first SQLite backup content is unexpected");
    }
    if (fs::exists(oldBackup1) || !fs::exists(oldBackup2) || CountBackups(backupDir, dbPath) != 2)
    {
        return Fail("SQLite backup retention kept unexpected files after first backup");
    }

    connection = pool.GetConnection();
    if (!connection || !connection->QueryNoReturn("INSERT INTO items (name) VALUES ('three');"))
    {
        return Fail("inserting third row for periodic SQLite backup failed");
    }
    pool.ReConnection(std::move(connection));

    const auto secondBackupReady = [&pool, &firstBackup]()
    {
        const Sql::DbPoolBackupStatus status = pool.GetBackupStatus();
        return status.lastSucceeded && status.lastBackupOutput != firstBackup.u8string();
    };
    if (!WaitFor(secondBackupReady, std::chrono::seconds(6)))
    {
        return Fail("periodic SQLite backup did not create a second file in time");
    }
    const Sql::DbPoolBackupStatus secondStatus = pool.GetBackupStatus();
    const fs::path secondBackup = fs::u8path(secondStatus.lastBackupOutput);
    // 第三行写入与第二次周期备份并发发生，快照可能包含 2 行或 3 行
    const bool secondBackupIsValid = HasRowCount(secondStatus.lastBackupOutput, 2) ||
                                     HasRowCount(secondStatus.lastBackupOutput, 3);
    if (!secondStatus.lastSucceeded || !secondStatus.lastError.empty() || secondBackup == firstBackup ||
        !fs::exists(secondBackup) || !secondBackupIsValid)
    {
        return Fail("second SQLite backup content is unexpected");
    }
    if (fs::exists(oldBackup2) || !fs::exists(firstBackup) || !fs::exists(secondBackup) ||
        CountBackups(backupDir, dbPath) != 2)
    {
        return Fail("SQLite backup retention kept unexpected files after second backup");
    }

    if (pool.StopBackup() != Sql::DbPoolResult::Success)
    {
        return Fail("StopBackup() failed");
    }
    if (pool.IsBackupRunning() || pool.GetBackupStatus().running)
    {
        return Fail("SQLite backup task should not be running after stop");
    }
    if (pool.StopBackup() != Sql::DbPoolResult::Success)
    {
        return Fail("repeated StopBackup() failed");
    }
    const std::size_t backupCountAfterStop = CountBackups(backupDir, dbPath);
    const std::string lastBackupAfterStop = pool.GetBackupStatus().lastBackupOutput;
    std::this_thread::sleep_for(std::chrono::milliseconds(2300));
    if (pool.IsBackupRunning() || CountBackups(backupDir, dbPath) != backupCountAfterStop ||
        pool.GetBackupStatus().lastBackupOutput != lastBackupAfterStop)
    {
        return Fail("SQLite backup task kept running after stop");
    }

    Sql::DbPoolBackupConfig invalidConfig = backupConfig;
    invalidConfig.intervalSeconds = 0;
    if (pool.StartBackup(invalidConfig) != Sql::DbPoolResult::InvalidParam ||
        pool.IsBackupRunning())
    {
        return Fail("zero SQLite backup interval should be rejected");
    }

    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::shutdown() after SQLite backup test failed");
    }
    if (pool.StartBackup(backupConfig) != Sql::DbPoolResult::NotInitialized)
    {
        return Fail("StartBackup() on a closed pool should report NotInitialized");
    }

    poolConfig.backup.enabled = true;
    poolConfig.backup.backupDirectory = autoBackupDir.u8string();
    poolConfig.backup.intervalSeconds = 3600;
    poolConfig.backup.maxBackups = 2;
    if (pool.init<Sql::SQLite::Connection>(poolConfig, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() with SQLite backup auto-start failed");
    }
    if (!pool.IsBackupRunning())
    {
        return Fail("SQLite backup should auto-start when enabled");
    }
    if (!WaitFor(hasBackupResult, std::chrono::seconds(5)))
    {
        return Fail("auto-started SQLite backup did not finish in time");
    }
    const Sql::DbPoolBackupStatus autoStatus = pool.GetBackupStatus();
    if (!autoStatus.lastSucceeded || autoStatus.lastBackupOutput.empty() ||
        !fs::exists(fs::u8path(autoStatus.lastBackupOutput)) || !HasRowCount(autoStatus.lastBackupOutput, 3))
    {
        return Fail("auto-started SQLite backup content is unexpected");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() with auto-started SQLite backup failed");
    }
    if (pool.IsBackupRunning())
    {
        return Fail("shutdown() did not stop SQLite backup");
    }

    if (!CreateEmptyFile(notADirectory))
    {
        return Fail("could not create non-directory SQLite backup path fixture");
    }
    poolConfig.backup.backupDirectory = notADirectory.u8string();
    poolConfig.backup.intervalSeconds = 3600;
    poolConfig.backup.enabled = true;
    if (pool.init<Sql::SQLite::Connection>(poolConfig, sqliteConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() for SQLite backup failure-status test failed");
    }
    const auto failed = [&pool]()
    { return !pool.GetBackupStatus().lastError.empty(); };
    if (!WaitFor(failed, std::chrono::seconds(5)))
    {
        return Fail("failed SQLite backup did not report an error");
    }
    const Sql::DbPoolBackupStatus failedStatus = pool.GetBackupStatus();
    if (failedStatus.lastSucceeded || failedStatus.lastError.empty() || !failedStatus.running)
    {
        return Fail("SQLite backup failure status is unexpected");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after SQLite backup failure-status test failed");
    }

    poolConfig.backup = Sql::DbPoolBackupConfig{};
    Sql::SQLite::Config memoryConfig;
    memoryConfig.path = ":memory:";
    if (pool.init<Sql::SQLite::Connection>(poolConfig, memoryConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("DbPool::init() for SQLite memory backup rejection test failed");
    }
    if (pool.StartBackup(backupConfig) != Sql::DbPoolResult::InvalidParam ||
        pool.IsBackupRunning())
    {
        return Fail("SQLite in-memory database should reject backup");
    }

    // 替换为自定义备份组件，验证 DbPool 的通用管理流程不依赖 SQLite 实现
    auto fakeComponent = std::make_shared<FakeBackupComponent>();
    pool.SetBackupComponent(fakeComponent);
    if (pool.StartBackup(backupConfig) != Sql::DbPoolResult::Success)
    {
        return Fail("StartBackup() with replacement component failed");
    }
    const auto fakeBackupReady = [&pool]()
    {
        const Sql::DbPoolBackupStatus status = pool.GetBackupStatus();
        return status.lastSucceeded && !status.lastBackupOutput.empty();
    };
    if (!WaitFor(fakeBackupReady, std::chrono::seconds(5)))
    {
        return Fail("replacement backup component did not run in time");
    }
    const Sql::DbPoolBackupStatus fakeStatus = pool.GetBackupStatus();
    const fs::path fakeOutput = fs::u8path(fakeStatus.lastBackupOutput);
    std::ifstream fakeFile(fakeOutput, std::ios::binary);
    std::string fakeContent;
    std::getline(fakeFile, fakeContent);
    if (fakeStatus.component != "fake" || !fakeStatus.running || fakeComponent->runs.load() == 0 ||
        !fs::exists(fakeOutput) || fakeContent != "fake-backup")
    {
        return Fail("replacement backup component status is unexpected");
    }
    if (pool.StopBackup() != Sql::DbPoolResult::Success || pool.IsBackupRunning())
    {
        return Fail("StopBackup() after replacement component test failed");
    }
    if (pool.shutdown() != Sql::DbPoolResult::Success)
    {
        return Fail("shutdown() after replacement component test failed");
    }

    fs::remove_all(backupDir, cleanupError);
    fs::remove_all(autoBackupDir, cleanupError);
    fs::remove(notADirectory, cleanupError);
    fs::remove(dbPath, cleanupError);
    std::printf("dbpool sqlite backup smoke test passed\n");
    return 0;
}
