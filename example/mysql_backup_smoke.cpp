/// @file        mysql_backup_smoke.cpp
/// @brief       通用备份接口的 MySQL 组件冒烟测试：mysqldump 调用、命名、失败清理与保留策略
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "MySQL_Backup.h"
#include "MySQL_Connection.h"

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

    static_assert(std::is_base_of<Sql::DbPoolBackupBase, Sql::MySQL::MySQLBackupComponent>::value,
                  "MySQLBackupComponent must derive from Sql::DbPoolBackupBase");

    int Fail(const std::string& what)
    {
        std::printf("dbpool mysql backup smoke test FAILED: %s\n", what.c_str());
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
        return Fail("fake mysqldump executable path argument is missing");
    }
    const fs::path fakeMysqldump = fs::u8path(argv[1]);
    if (!fs::exists(fakeMysqldump))
    {
        return Fail("fake mysqldump executable does not exist");
    }

    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path backupDir =
        fs::current_path() / ("dbpool_mysql_backup_smoke_" + std::to_string(suffix) + "_backups");
    std::error_code cleanupError;
    fs::remove_all(backupDir, cleanupError);
    if (!fs::create_directories(backupDir, cleanupError) && cleanupError)
    {
        return Fail("could not create MySQL backup directory");
    }

    Sql::DbPoolBackupConfig defaults;
    if (defaults.enabled || defaults.intervalSeconds != 3600 || defaults.maxBackups != 10)
    {
        return Fail("unexpected MySQL backup default configuration");
    }

    Sql::MySQL::MySQLBackupComponent component;
    if (component.Name() != "mysql")
    {
        return Fail("MySQL backup component name is unexpected");
    }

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
        return Fail("MySQL backup component was not auto-registered");
    }
    pool.SetBackupComponent(nullptr);
    if (!StartBackupThrows(pool))
    {
        return Fail("clearing the backup component did not restore the unavailable exception");
    }
    Sql::MySQL::Connection::RegisterBackupComponent();
    if (pool.StartBackup(Sql::DbPoolBackupConfig{}) != Sql::DbPoolResult::NotInitialized)
    {
        return Fail("MySQL backup component was not registered explicitly");
    }

    Sql::MySQL::Config config;
    config.host = "127.0.0.1";
    config.port = 55433;
    config.user = "tester";
    config.password = "test-password";
    config.database = "dbpool_backup_test";
    config.mysqldumpPath = fakeMysqldump.u8string();

    Sql::MySQL::MySQLBackupComponent unconfigured;
    Sql::DbPoolBackupSource source;
    std::string error;
    if (unconfigured.ResolveSource(std::any{42}, source, error) || error.empty())
    {
        return Fail("non-MySQL connection config should be rejected");
    }
    Sql::MySQL::Config emptyDatabase = config;
    emptyDatabase.database.clear();
    if (unconfigured.ResolveSource(std::any(emptyDatabase), source, error) || error.empty())
    {
        return Fail("empty MySQL database name should be rejected");
    }

    Sql::MySQL::Config specialConfig = config;
    specialConfig.database = "db/name:test";
    Sql::MySQL::MySQLBackupComponent specialComponent;
    if (!specialComponent.ResolveSource(std::any(specialConfig), source, error) ||
        source.type != Sql::DbPoolBackupSourceType::Database || source.identifier != "db_name_test")
    {
        return Fail("MySQL backup source name was not sanitized as expected");
    }

    if (!component.ResolveSource(std::any(config), source, error) || !error.empty() ||
        source.type != Sql::DbPoolBackupSourceType::Database || source.identifier != "dbpool_backup_test")
    {
        return Fail("valid MySQL connection config was not resolved");
    }
    const Sql::MySQL::Config* resolvedConfig = std::any_cast<Sql::MySQL::Config>(&source.connectionConfig);
    if (resolvedConfig == nullptr || resolvedConfig->database != config.database ||
        resolvedConfig->mysqldumpPath != config.mysqldumpPath)
    {
        return Fail("MySQL backup source did not carry the connection config snapshot");
    }

    const fs::path oldBackup1 = backupDir / (source.identifier + ".backup-20000101-000000-000.bak");
    const fs::path oldBackup2 = backupDir / (source.identifier + ".backup-20000101-000001-000.bak");
    if (!CreateEmptyFile(oldBackup1) || !CreateEmptyFile(oldBackup2))
    {
        return Fail("could not create old MySQL backup fixtures");
    }

    Sql::DbPoolBackupConfig backupConfig;
    backupConfig.backupDirectory = backupDir.u8string();
    backupConfig.intervalSeconds = 3600;
    backupConfig.maxBackups = 2;
    std::string output;
    if (!component.Backup(source, backupConfig, output, error) || !error.empty())
    {
        std::printf("MySQL backup error: %s\n", error.c_str());
        return Fail("MySQL backup failed");
    }
    const fs::path outputPath = fs::u8path(output);
    if (output.empty() || !fs::exists(outputPath))
    {
        return Fail("MySQL backup file was not created");
    }

    const std::string outputName = outputPath.filename().u8string();
    const std::string backupPrefix = source.identifier + ".backup-";
    const std::string backupSuffix = ".bak";
    if (outputName.size() < backupPrefix.size() + backupSuffix.size() ||
        outputName.compare(0, backupPrefix.size(), backupPrefix) != 0 ||
        outputName.compare(outputName.size() - backupSuffix.size(), backupSuffix.size(), backupSuffix) != 0)
    {
        return Fail("MySQL backup file name is unexpected");
    }

    const std::string content = ReadFile(outputPath);
    if (content.find("fake mysqldump\n") == std::string::npos ||
        content.find("dbname=dbpool_backup_test\n") == std::string::npos ||
        content.find("host=127.0.0.1\n") == std::string::npos || content.find("port=55433\n") == std::string::npos ||
        content.find("user=tester\n") == std::string::npos ||
        content.find("single_transaction=1\n") == std::string::npos ||
        content.find("routines=1\n") == std::string::npos || content.find("events=1\n") == std::string::npos ||
        content.find("triggers=1\n") == std::string::npos ||
        content.find("no_tablespaces=1\n") == std::string::npos ||
        content.find("hex_blob=1\n") == std::string::npos ||
        content.find("password_present=1\n") == std::string::npos ||
        content.find("password_in_args=0\n") == std::string::npos ||
        content.find("test-password") != std::string::npos)
    {
        return Fail("mysqldump arguments or environment were not passed as expected");
    }
    if (fs::exists(oldBackup1) || !fs::exists(oldBackup2) ||
        CountBackups(backupDir, source.identifier) != 2 || CountRegularFiles(backupDir) != 2)
    {
        return Fail("MySQL backup retention kept unexpected files");
    }

    Sql::MySQL::Config failConfig = config;
    failConfig.database = "fail_database";
    Sql::DbPoolBackupSource failSource;
    if (!component.ResolveSource(std::any(failConfig), failSource, error))
    {
        return Fail("failure-test MySQL config was not resolved");
    }
    std::string failOutput;
    if (component.Backup(failSource, backupConfig, failOutput, error) || !failOutput.empty())
    {
        return Fail("failed mysqldump execution was reported as success");
    }
    if (error.find("mysqldump") == std::string::npos || error.find("fake mysqldump failure") == std::string::npos)
    {
        std::printf("MySQL backup failure error: %s\n", error.c_str());
        return Fail("mysqldump failure reason was not reported");
    }
    if (CountBackups(backupDir, failSource.identifier) != 0 || CountRegularFiles(backupDir) != 2)
    {
        return Fail("failed MySQL backup left unexpected files");
    }

    Sql::MySQL::Config missingExecutable = config;
    missingExecutable.mysqldumpPath = "dbpool_missing_mysqldump_executable";
    Sql::DbPoolBackupSource missingSource;
    if (!component.ResolveSource(std::any(missingExecutable), missingSource, error))
    {
        return Fail("missing-executable MySQL config was not resolved");
    }
    std::string missingOutput;
    if (component.Backup(missingSource, backupConfig, missingOutput, error) || !missingOutput.empty() ||
        error.find("mysqldump") == std::string::npos)
    {
        return Fail("missing mysqldump executable was not reported as a failure");
    }
    if (CountRegularFiles(backupDir) != 2)
    {
        return Fail("missing mysqldump left unexpected files");
    }

    Sql::MySQL::MySQLBackupComponent noSource;
    Sql::DbPoolBackupSource invalidSource;
    std::string noSourceOutput;
    if (noSource.Backup(invalidSource, backupConfig, noSourceOutput, error) || !noSourceOutput.empty() ||
        error.find("备份源类型无效") == std::string::npos)
    {
        return Fail("backup with an invalid backup source should fail");
    }
    if (CountRegularFiles(backupDir) != 2)
    {
        return Fail("backup with an invalid MySQL backup source left unexpected files");
    }

    // 可选真实集成验证：由环境变量提供 MySQL 连接和真实 mysqldump，不在默认 CTest 中启用
    if (GetEnvironment("DBPOOL_MYSQL_BACKUP_REAL_TEST") == "1")
    {
        Sql::MySQL::Config realConfig;
        const std::string host = GetEnvironment("DBPOOL_MYSQL_HOST");
        if (!host.empty())
        {
            realConfig.host = host;
        }
        const std::string port = GetEnvironment("DBPOOL_MYSQL_PORT");
        if (!port.empty())
        {
            try
            {
                const unsigned long parsed = std::stoul(port);
                if (parsed == 0 || parsed > 65535)
                {
                    return Fail("invalid DBPOOL_MYSQL_PORT for real MySQL backup test");
                }
                realConfig.port = static_cast<unsigned short>(parsed);
            }
            catch (...)
            {
                return Fail("invalid DBPOOL_MYSQL_PORT for real MySQL backup test");
            }
        }
        realConfig.user = GetEnvironment("DBPOOL_MYSQL_USER");
        realConfig.password = GetEnvironment("DBPOOL_MYSQL_PASSWORD");
        realConfig.database = GetEnvironment("DBPOOL_MYSQL_DATABASE");
        realConfig.mysqldumpPath = GetEnvironment("DBPOOL_MYSQL_DUMP_PATH");
        if (realConfig.mysqldumpPath.empty())
        {
            realConfig.mysqldumpPath = "mysqldump";
        }
        if (realConfig.database.empty())
        {
            return Fail("DBPOOL_MYSQL_DATABASE must be set for real MySQL backup test");
        }

        Sql::MySQL::MySQLBackupComponent realComponent;
        Sql::DbPoolBackupSource realSource;
        if (!realComponent.ResolveSource(std::any(realConfig), realSource, error) || !error.empty())
        {
            return Fail("real MySQL backup source could not be resolved");
        }
        Sql::DbPoolBackupConfig realBackupConfig;
        realBackupConfig.backupDirectory = (backupDir / "real").u8string();
        realBackupConfig.intervalSeconds = 3600;
        realBackupConfig.maxBackups = 1;
        std::string realOutput;
        if (!realComponent.Backup(realSource, realBackupConfig, realOutput, error) || !error.empty())
        {
            std::printf("real MySQL backup error: %s\n", error.c_str());
            return Fail("real MySQL backup failed");
        }
        const fs::path realOutputPath = fs::u8path(realOutput);
        const std::string realContent = ReadFile(realOutputPath);
        if (!fs::exists(realOutputPath) || realContent.empty() ||
            realContent.find("MySQL dump") == std::string::npos ||
            realContent.find("items") == std::string::npos)
        {
            return Fail("real MySQL backup content is unexpected");
        }
        std::printf("dbpool mysql real mysqldump backup check passed\n");
    }

    fs::remove_all(backupDir, cleanupError);
    std::printf("dbpool mysql backup smoke test passed\n");
    return 0;
}
