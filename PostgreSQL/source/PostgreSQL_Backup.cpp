/// @file        PostgreSQL/source/PostgreSQL_Backup.cpp
/// @brief       PostgreSQL 备份组件实现：继承 DbPoolBackupBase，调用 pg_dump 并注册到 DbPool
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "PostgreSQL_Backup.h"

#include "DbPool.h"
#include "DbPoolProcess.h"
#include "PostgreSQL_Connection.h"
#include "PostgreSQL_Snapshot.h"

#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace Sql::PostgreSQL
{
    namespace
    {
        namespace fs = std::filesystem;
    } // namespace

    /// @brief 构造 PostgreSQL 备份组件
    PostgreSQLBackupComponent::PostgreSQLBackupComponent() : DbPoolBackupBase("postgresql")
    {
    }

    /// @brief 校验 PostgreSQL 配置并生成携带连接快照的 Database 备份源
    bool PostgreSQLBackupComponent::ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                                                  std::string& error)
    {
        source = DbPoolBackupSource{};
        error.clear();

        const Config* config = std::any_cast<Config>(&connectionConfig);
        if (config == nullptr)
        {
            error = "当前连接池不是 PostgreSQL 连接池";
            return false;
        }
        if (config->database.empty())
        {
            error = "PostgreSQL 数据库名为空，无法备份";
            return false;
        }

        source.type = DbPoolBackupSourceType::Database;
        source.identifier = DbPoolBackupBase::SanitizeSourceName(config->database);
        source.connectionConfig = *config;
        return true;
    }

    /// @brief 调用 pg_dump 将当前数据库导出为 plain SQL 备份文件
    bool PostgreSQLBackupComponent::BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                                                 std::string& error)
    {
        error.clear();
        if (source.type != DbPoolBackupSourceType::Database)
        {
            error = "PostgreSQL 备份源类型不正确";
            return false;
        }
        const Config* stored = std::any_cast<Config>(&source.connectionConfig);
        if (stored == nullptr)
        {
            error = "PostgreSQL 备份源缺少连接配置";
            return false;
        }
        const Config config = *stored;
        if (destination.empty())
        {
            error = "备份目标文件为空";
            return false;
        }

        const std::string executable = config.pgDumpPath.empty() ? std::string("pg_dump") : config.pgDumpPath;
        std::vector<std::string> arguments;
        arguments.emplace_back("--no-password");
        arguments.emplace_back("--format=plain");
        if (!config.host.empty())
        {
            arguments.emplace_back("--host");
            arguments.emplace_back(config.host);
        }
        if (config.port != 0)
        {
            arguments.emplace_back("--port");
            arguments.emplace_back(std::to_string(config.port));
        }
        if (!config.user.empty())
        {
            arguments.emplace_back("--username");
            arguments.emplace_back(config.user);
        }
        arguments.emplace_back("--dbname");
        arguments.emplace_back(config.database);
        arguments.emplace_back("--file");
        arguments.emplace_back(destination);

        std::vector<std::pair<std::string, std::string>> environment;
        if (!config.password.empty())
        {
            environment.emplace_back("PGPASSWORD", config.password);
        }
        if (!config.sslMode.empty())
        {
            environment.emplace_back("PGSSLMODE", config.sslMode);
        }
        if (!config.applicationName.empty())
        {
            environment.emplace_back("PGAPPNAME", config.applicationName);
        }
        if (config.connectTimeoutSeconds > 0)
        {
            environment.emplace_back("PGCONNECT_TIMEOUT", std::to_string(config.connectTimeoutSeconds));
        }

        const fs::path logPath = fs::u8path(destination + ".pg_dump.log");
        const Sql::Detail::ProcessResult process = Sql::Detail::RunProcess(executable, arguments, environment, logPath);
        if (!process.error.empty())
        {
            error = process.error;
            if (!process.output.empty())
            {
                error += "：" + process.output;
            }
            return false;
        }
        if (!process.started || process.exitCode != 0)
        {
            error = "pg_dump 执行失败（退出码 " + std::to_string(process.exitCode) + "）";
            if (!process.output.empty())
            {
                error += "：" + process.output;
            }
            return false;
        }

        std::error_code fileError;
        const fs::path outputPath = fs::u8path(destination);
        if (!fs::exists(outputPath, fileError) || fileError)
        {
            error = "pg_dump 未生成备份文件";
            if (fileError)
            {
                error += "：" + fileError.message();
            }
            return false;
        }
        if (!fs::is_regular_file(outputPath, fileError) || fileError)
        {
            error = "pg_dump 生成的备份路径不是普通文件";
            return false;
        }
        return true;
    }

    /// @brief 向 DbPool 注册 PostgreSQL 备份组件
    void Connection::RegisterBackupComponent()
    {
        DbPool::Instance().RegisterSnapshotDriver(CreateSnapshotDriver());
        DbPool::Instance().SetBackupComponent(std::make_shared<PostgreSQLBackupComponent>());
    }

    namespace
    {
        /// @brief PostgreSQL 适配组件加载时自动向 DbPool 注册备份组件
        struct PostgreSQLBackupRegistrar
        {
            PostgreSQLBackupRegistrar()
            {
                Connection::RegisterBackupComponent();
            }
        };

        const PostgreSQLBackupRegistrar g_postgresqlBackupRegistrar;
    } // namespace
} // namespace Sql::PostgreSQL
