/// @file        SQLite/source/SQLite_Backup.cpp
/// @brief       SQLite 备份组件实现：继承 DbPoolBackupBase 并注册到 DbPool
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "SQLite_Backup.h"
#include "SQLite_Connection.h"
#include "SQLite_Snapshot.h"

#include <chrono>
#include <memory>
#include <string>

namespace Sql::SQLite
{
    namespace
    {
        /// @brief 从连接池保存的后端配置中解析 SQLite 文件数据库路径
        bool ResolveSourcePath(const std::any& connectionConfig, std::string& sourcePath, std::string& error)
        {
            const Config* config = std::any_cast<Config>(&connectionConfig);
            if (config == nullptr)
            {
                error = "当前连接池不是 SQLite 连接池";
                return false;
            }
            if (config->path.empty() || config->path == ":memory:" ||
                (config->openFlags & SQLITE_OPEN_MEMORY) != 0)
            {
                error = "SQLite 内存数据库不支持备份，请使用文件数据库";
                return false;
            }
            if (config->path.rfind("file:", 0) == 0)
            {
                error = "SQLite URI 路径不支持备份，请使用普通文件路径";
                return false;
            }
            sourcePath = config->path;
            return true;
        }

        /// @brief 使用 SQLite 在线备份 API 将源数据库完整复制到目标备份文件
        bool CopyDatabase(const std::string& sourcePath, const std::string& destinationPath, std::string& error)
        {
            sqlite3* source = nullptr;
            sqlite3* destination = nullptr;
            const int sourceOpen = sqlite3_open_v2(sourcePath.c_str(), &source, SQLITE_OPEN_READONLY, nullptr);
            if (sourceOpen != SQLITE_OK)
            {
                error = "打开 SQLite 源数据库失败：" +
                        std::string(source != nullptr ? sqlite3_errmsg(source) : sqlite3_errstr(sourceOpen));
                if (source != nullptr)
                {
                    sqlite3_close(source);
                }
                return false;
            }

            const int destinationOpen =
                sqlite3_open_v2(destinationPath.c_str(), &destination, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                                nullptr);
            if (destinationOpen != SQLITE_OK)
            {
                error = "创建 SQLite 备份文件失败：" +
                        std::string(destination != nullptr ? sqlite3_errmsg(destination)
                                                           : sqlite3_errstr(destinationOpen));
                sqlite3_close(source);
                if (destination != nullptr)
                {
                    sqlite3_close(destination);
                }
                return false;
            }
            sqlite3_busy_timeout(source, 2000);
            sqlite3_busy_timeout(destination, 2000);

            sqlite3_backup* backup = sqlite3_backup_init(destination, "main", source, "main");
            bool succeeded = false;
            if (backup == nullptr)
            {
                error = "启动 SQLite 在线备份失败：" + std::string(sqlite3_errmsg(destination));
            }
            else
            {
                int stepResult = SQLITE_OK;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                while (true)
                {
                    stepResult = sqlite3_backup_step(backup, -1);
                    if (stepResult == SQLITE_OK)
                    {
                        continue;
                    }
                    if ((stepResult == SQLITE_BUSY || stepResult == SQLITE_LOCKED) &&
                        std::chrono::steady_clock::now() < deadline)
                    {
                        sqlite3_sleep(25);
                        continue;
                    }
                    break;
                }

                const int finishResult = sqlite3_backup_finish(backup);
                if (stepResult == SQLITE_DONE && finishResult == SQLITE_OK)
                {
                    succeeded = true;
                }
                else
                {
                    const int code = (stepResult == SQLITE_DONE) ? finishResult : stepResult;
                    error = "SQLite 在线备份失败：" +
                            std::string(code == SQLITE_BUSY || code == SQLITE_LOCKED
                                            ? sqlite3_errstr(code)
                                            : sqlite3_errmsg(destination));
                }
            }
            sqlite3_close(destination);
            sqlite3_close(source);
            return succeeded;
        }
    } // namespace

    /// @brief 构造 SQLite 备份组件
    SQLiteBackupComponent::SQLiteBackupComponent() : DbPoolBackupBase("sqlite")
    {
    }

    /// @brief 解析 SQLite 文件数据库备份源
    bool SQLiteBackupComponent::ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                                              std::string& error)
    {
        source = DbPoolBackupSource{};
        std::string sourcePath;
        if (!ResolveSourcePath(connectionConfig, sourcePath, error))
        {
            return false;
        }
        source.type = DbPoolBackupSourceType::File;
        source.identifier = std::move(sourcePath);
        const Config* config = std::any_cast<Config>(&connectionConfig);
        if (config != nullptr)
        {
            source.connectionConfig = *config;
        }
        return true;
    }

    /// @brief 执行 SQLite 在线备份
    bool SQLiteBackupComponent::BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                                             std::string& error)
    {
        if (source.type != DbPoolBackupSourceType::File)
        {
            error = "SQLite 备份源类型不正确";
            return false;
        }
        return CopyDatabase(source.identifier, destination, error);
    }

    /// @brief 向 DbPool 注册 SQLite 备份组件
    void Connection::RegisterBackupComponent()
    {
        DbPool::Instance().RegisterSnapshotDriver(CreateSnapshotDriver());
        DbPool::Instance().SetBackupComponent(std::make_shared<SQLiteBackupComponent>());
    }

    namespace
    {
        /// @brief SQLite 适配组件加载时自动向 DbPool 注册备份组件
        struct SQLiteBackupRegistrar
        {
            SQLiteBackupRegistrar()
            {
                Connection::RegisterBackupComponent();
            }
        };

        const SQLiteBackupRegistrar g_sqliteBackupRegistrar;
    } // namespace
} // namespace Sql::SQLite
