/// @file        postgresql_backup_smoke.cpp
/// @brief       通用备份接口的 PostgreSQL 组件冒烟测试：pg_dump 调用、命名、失败清理与保留策略
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "PostgreSQL_Backup.h"
#include "PostgreSQL_Connection.h"

#include <any>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>

namespace
{
    namespace fs = std::filesystem;

    static_assert(std::is_base_of<Sql::DbPoolBackupBase, Sql::PostgreSQL::PostgreSQLBackupComponent>::value,
                  "PostgreSQLBackupComponent must derive from Sql::DbPoolBackupBase");

    int Fail(const std::string& what)
    {
        std::printf("dbpool postgresql backup smoke test FAILED: %s\n", what.c_str());
        return 1;
    }

    bool CreateEmptyFile(const fs::path& path)
    {
        std::ofstream file(path, std::ios::binary);
        return file.good();
    }

    std::string ReadFile(const fs::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            return {};
        }
        return std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    }

    std::size_t CountRegularFiles(const fs::path& directory)
    {
        std::size_t count = 0;
        std::error_code error;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
        {
            std::error_code typeError;
            if (it->is_regular_file(typeError))
            {
                ++count;
            }
        }
        return count;
    }

    std::size_t CountBackups(const fs::path& directory, const std::string& sourceName)
    {
        const std::string prefix = sourceName + ".backup-";
        const std::string suffix = ".bak";
        std::size_t count = 0;
        std::error_code error;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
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

    bool StartBackupThrows(Sql::DbPool& pool)
    {
        try
        {
            (void)pool.StartBackup(Sql::DbPoolBackupConfig{});
            return false;
        }
        catch (const std::runtime_error&)
        {
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    std::string GetEnvironment(const char* name)
    {
        const char* value = std::getenv(name);
        return value != nullptr ? std::string(value) : std::string();
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2 || argv[1] == nullptr || argv[1][0] == '\0')
    {
        return Fail("fake pg_dump executable path argument is missing");
    }
    const fs::path fakePgDump = fs::u8path(argv[1]);
    if (!fs::exists(fakePgDump))
    {
        return Fail("fake pg_dump executable does not exist");
    }

    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path backupDir =
        fs::current_path() / ("dbpool_postgresql_backup_smoke_" + std::to_string(suffix) + "_backups");
    std::error_code cleanupError;
    fs::remove_all(backupDir, cleanupError);
    if (!fs::create_directories(backupDir, cleanupError) && cleanupError)
    {
        return Fail("could not create PostgreSQL backup directory");
    }

    Sql::DbPoolBackupConfig defaults;
    if (defaults.enabled || defaults.intervalSeconds != 3600 || defaults.maxBackups != 10)
    {
        return Fail("unexpected PostgreSQL backup default configuration");
    }

    Sql::PostgreSQL::PostgreSQLBackupComponent component;
    if (component.Name() != "postgresql")
    {
        return Fail("PostgreSQL backup component name is unexpected");
    }

    // PostgreSQL 适配组件加载时自动注册备份组件；清除后应能通过 RegisterBackupComponent() 恢复
    Sql::DbPool& pool = Sql::DbPool::Instance();
    bool autoRegistered = false;
    try
    {
        autoRegistered = pool.StartBackup(Sql::DbPoolBackupConfig{}) == Sql::DbPoolResult::NotInitialized;
    }
    catch (const std::runtime_error&)
    {
        autoRegistered = false;
    }
    if (!autoRegistered)
    {
        return Fail("PostgreSQL backup component was not auto-registered");
    }
    pool.SetBackupComponent(nullptr);
    if (!StartBackupThrows(pool))
    {
        return Fail("clearing the backup component did not restore the unavailable exception");
    }
    Sql::PostgreSQL::Connection::RegisterBackupComponent();
    if (pool.StartBackup(Sql::DbPoolBackupConfig{}) != Sql::DbPoolResult::NotInitialized)
    {
        return Fail("PostgreSQL backup component was not registered explicitly");
    }

    Sql::PostgreSQL::Config config;
    config.host = "127.0.0.1";
    config.port = 55432;
    config.user = "tester";
    config.password = "test-password";
    config.database = "dbpool_backup_test";
    config.sslMode = "require";
    config.applicationName = "dbpool-backup-smoke";
    config.connectTimeoutSeconds = 7;
    config.pgDumpPath = fakePgDump.u8string();

    Sql::PostgreSQL::PostgreSQLBackupComponent unconfigured;
    Sql::DbPoolBackupSource source;
    std::string error;
    if (unconfigured.ResolveSource(std::any{42}, source, error) || error.empty())
    {
        return Fail("non-PostgreSQL connection config should be rejected");
    }
    Sql::PostgreSQL::Config emptyDatabase = config;
    emptyDatabase.database.clear();
    if (unconfigured.ResolveSource(std::any(emptyDatabase), source, error) || error.empty())
    {
        return Fail("empty PostgreSQL database name should be rejected");
    }

    Sql::PostgreSQL::Config specialConfig = config;
    specialConfig.database = "db/name:test";
    Sql::PostgreSQL::PostgreSQLBackupComponent specialComponent;
    if (!specialComponent.ResolveSource(std::any(specialConfig), source, error) ||
        source.type != Sql::DbPoolBackupSourceType::Database || source.identifier != "db_name_test")
    {
        return Fail("PostgreSQL backup source name was not sanitized as expected");
    }

    if (!component.ResolveSource(std::any(config), source, error) || !error.empty() ||
        source.type != Sql::DbPoolBackupSourceType::Database || source.identifier != "dbpool_backup_test")
    {
        return Fail("valid PostgreSQL connection config was not resolved");
    }
    const Sql::PostgreSQL::Config* resolvedConfig =
        std::any_cast<Sql::PostgreSQL::Config>(&source.connectionConfig);
    if (resolvedConfig == nullptr || resolvedConfig->database != config.database ||
        resolvedConfig->pgDumpPath != config.pgDumpPath)
    {
        return Fail("PostgreSQL backup source did not carry the connection config snapshot");
    }

    const fs::path oldBackup1 = backupDir / (source.identifier + ".backup-20000101-000000-000.bak");
    const fs::path oldBackup2 = backupDir / (source.identifier + ".backup-20000101-000001-000.bak");
    if (!CreateEmptyFile(oldBackup1) || !CreateEmptyFile(oldBackup2))
    {
        return Fail("could not create old PostgreSQL backup fixtures");
    }

    Sql::DbPoolBackupConfig backupConfig;
    backupConfig.backupDirectory = backupDir.u8string();
    backupConfig.intervalSeconds = 3600;
    backupConfig.maxBackups = 2;
    std::string output;
    if (!component.Backup(source, backupConfig, output, error) || !error.empty())
    {
        std::printf("PostgreSQL backup error: %s\n", error.c_str());
        return Fail("PostgreSQL backup failed");
    }
    const fs::path outputPath = fs::u8path(output);
    if (output.empty() || !fs::exists(outputPath))
    {
        return Fail("PostgreSQL backup file was not created");
    }

    const std::string outputName = outputPath.filename().u8string();
    const std::string backupPrefix = source.identifier + ".backup-";
    const std::string backupSuffix = ".bak";
    if (outputName.size() < backupPrefix.size() + backupSuffix.size() ||
        outputName.compare(0, backupPrefix.size(), backupPrefix) != 0 ||
        outputName.compare(outputName.size() - backupSuffix.size(), backupSuffix.size(), backupSuffix) != 0)
    {
        return Fail("PostgreSQL backup file name is unexpected");
    }

    const std::string content = ReadFile(outputPath);
    if (content.find("fake pg_dump\n") == std::string::npos ||
        content.find("dbname=dbpool_backup_test\n") == std::string::npos ||
        content.find("host=127.0.0.1\n") == std::string::npos ||
        content.find("port=55432\n") == std::string::npos || content.find("username=tester\n") == std::string::npos ||
        content.find("format=plain\n") == std::string::npos ||
        content.find("password_present=1\n") == std::string::npos ||
        content.find("password_in_args=0\n") == std::string::npos ||
        content.find("sslmode=require\n") == std::string::npos ||
        content.find("appname=dbpool-backup-smoke\n") == std::string::npos ||
        content.find("timeout=7\n") == std::string::npos ||
        content.find("test-password") != std::string::npos)
    {
        return Fail("pg_dump arguments or environment were not passed as expected");
    }
    if (fs::exists(oldBackup1) || !fs::exists(oldBackup2) ||
        CountBackups(backupDir, source.identifier) != 2 ||
        CountRegularFiles(backupDir) != 2)
    {
        return Fail("PostgreSQL backup retention kept unexpected files");
    }

    Sql::PostgreSQL::Config failConfig = config;
    failConfig.database = "fail_database";
    Sql::DbPoolBackupSource failSource;
    if (!component.ResolveSource(std::any(failConfig), failSource, error))
    {
        return Fail("failure-test PostgreSQL config was not resolved");
    }
    std::string failOutput;
    if (component.Backup(failSource, backupConfig, failOutput, error) || !failOutput.empty())
    {
        return Fail("failed pg_dump execution was reported as success");
    }
    if (error.find("pg_dump") == std::string::npos || error.find("fake pg_dump failure") == std::string::npos)
    {
        std::printf("PostgreSQL backup failure error: %s\n", error.c_str());
        return Fail("pg_dump failure reason was not reported");
    }
    if (CountBackups(backupDir, failSource.identifier) != 0 || CountRegularFiles(backupDir) != 2)
    {
        return Fail("failed PostgreSQL backup left unexpected files");
    }

    Sql::PostgreSQL::Config missingExecutable = config;
    missingExecutable.pgDumpPath = "dbpool_missing_pg_dump_executable";
    Sql::DbPoolBackupSource missingSource;
    if (!component.ResolveSource(std::any(missingExecutable), missingSource, error))
    {
        return Fail("missing-executable PostgreSQL config was not resolved");
    }
    std::string missingOutput;
    if (component.Backup(missingSource, backupConfig, missingOutput, error) || !missingOutput.empty() ||
        error.find("pg_dump") == std::string::npos)
    {
        return Fail("missing pg_dump executable was not reported as a failure");
    }
    if (CountRegularFiles(backupDir) != 2)
    {
        return Fail("missing pg_dump left unexpected files");
    }

    Sql::PostgreSQL::PostgreSQLBackupComponent noSource;
    Sql::DbPoolBackupSource invalidSource;
    std::string noSourceOutput;
    if (noSource.Backup(invalidSource, backupConfig, noSourceOutput, error) || !noSourceOutput.empty() ||
        error.find("备份源类型无效") == std::string::npos)
    {
        return Fail("backup with an invalid backup source should fail");
    }
    if (CountRegularFiles(backupDir) != 2)
    {
        return Fail("backup with an invalid backup source left unexpected files");
    }

    // 可选真实集成验证：由环境变量提供 PostgreSQL 连接和真实 pg_dump，不在默认 CTest 中启用
    if (GetEnvironment("DBPOOL_POSTGRES_BACKUP_REAL_TEST") == "1")
    {
        Sql::PostgreSQL::Config realConfig;
        const std::string host = GetEnvironment("PGHOST");
        if (!host.empty())
        {
            realConfig.host = host;
        }
        const std::string port = GetEnvironment("PGPORT");
        if (!port.empty())
        {
            try
            {
                const unsigned long parsed = std::stoul(port);
                if (parsed == 0 || parsed > 65535)
                {
                    return Fail("invalid PGPORT for real PostgreSQL backup test");
                }
                realConfig.port = static_cast<unsigned short>(parsed);
            }
            catch (...)
            {
                return Fail("invalid PGPORT for real PostgreSQL backup test");
            }
        }
        realConfig.user = GetEnvironment("PGUSER");
        realConfig.password = GetEnvironment("PGPASSWORD");
        realConfig.database = GetEnvironment("PGDATABASE");
        realConfig.pgDumpPath = GetEnvironment("DBPOOL_PG_DUMP_PATH");
        if (realConfig.pgDumpPath.empty())
        {
            realConfig.pgDumpPath = "pg_dump";
        }
        const std::string sslMode = GetEnvironment("PGSSLMODE");
        if (!sslMode.empty())
        {
            realConfig.sslMode = sslMode;
        }
        if (realConfig.database.empty())
        {
            return Fail("PGDATABASE must be set for real PostgreSQL backup test");
        }

        Sql::PostgreSQL::PostgreSQLBackupComponent realComponent;
        Sql::DbPoolBackupSource realSource;
        if (!realComponent.ResolveSource(std::any(realConfig), realSource, error) || !error.empty())
        {
            return Fail("real PostgreSQL backup source could not be resolved");
        }
        Sql::DbPoolBackupConfig realBackupConfig;
        realBackupConfig.backupDirectory = (backupDir / "real").u8string();
        realBackupConfig.intervalSeconds = 3600;
        realBackupConfig.maxBackups = 1;
        std::string realOutput;
        if (!realComponent.Backup(realSource, realBackupConfig, realOutput, error) || !error.empty())
        {
            std::printf("real PostgreSQL backup error: %s\n", error.c_str());
            return Fail("real PostgreSQL backup failed");
        }
        const fs::path realOutputPath = fs::u8path(realOutput);
        const std::string realContent = ReadFile(realOutputPath);
        if (!fs::exists(realOutputPath) || realContent.empty() ||
            realContent.find("PostgreSQL database dump") == std::string::npos ||
            realContent.find("items") == std::string::npos)
        {
            return Fail("real PostgreSQL backup content is unexpected");
        }
        std::printf("dbpool postgresql real pg_dump backup check passed\n");
    }

    fs::remove_all(backupDir, cleanupError);
    std::printf("dbpool postgresql backup smoke test passed\n");
    return 0;
}
