/// @file        SQLServer/source/SQLServer_Backup.cpp
/// @brief       SQL Server 备份组件实现：生成包含结构、数据、索引与对象的 T-SQL 脚本
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "SQLServer_Backup.h"

#include "DbPool.h"
#include "DbPoolSnapshot.h"
#include "SQLServer_Connection.h"
#include "SQLServer_Snapshot.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Utils.h"

namespace Sql::SQLServer
{
    namespace
    {
        int ObjectRank(Detail::SnapshotObjectKind kind)
        {
            switch (kind)
            {
            case Detail::SnapshotObjectKind::Procedure:
            case Detail::SnapshotObjectKind::Function:
                return 0;
            case Detail::SnapshotObjectKind::View:
                return 1;
            case Detail::SnapshotObjectKind::Trigger:
                return 2;
            case Detail::SnapshotObjectKind::Event:
                return 3;
            }
            return 4;
        }

        bool WriteText(std::ofstream& stream, const std::string& text)
        {
            stream.write(text.data(), static_cast<std::streamsize>(text.size()));
            return stream.good();
        }

        void LogWarnings(const std::vector<std::string>& warnings)
        {
            for (const std::string& warning : warnings)
            {
                Utils::Out::Release::outWarn("SQL Server 文件备份：" + warning);
            }
        }
    } // namespace

    /// @brief 构造 SQL Server 备份组件
    SQLServerBackupComponent::SQLServerBackupComponent() : DbPoolBackupBase("sqlserver")
    {
    }

    /// @brief 解析 SQL Server 数据库备份源
    bool SQLServerBackupComponent::ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                                                std::string& error)
    {
        source = DbPoolBackupSource{};
        error.clear();
        const Config* config = std::any_cast<Config>(&connectionConfig);
        if (config == nullptr)
        {
            error = "当前连接池不是 SQL Server 连接池";
            return false;
        }
        if (config->database.empty() && config->connectionString.empty())
        {
            error = "SQL Server 数据库名为空，无法备份";
            return false;
        }
        source.type = DbPoolBackupSourceType::Database;
        source.identifier = SanitizeSourceName(config->database.empty() ? "sqlserver" : config->database);
        source.connectionConfig = *config;
        return true;
    }

    /// @brief 读取源库快照并写入 T-SQL 逻辑备份文件
    bool SQLServerBackupComponent::BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                                                std::string& error)
    {
        error.clear();
        if (source.type != DbPoolBackupSourceType::Database)
        {
            error = "SQL Server 备份源类型不正确";
            return false;
        }
        const Config* config = std::any_cast<Config>(&source.connectionConfig);
        if (config == nullptr)
        {
            error = "SQL Server 备份源缺少连接配置";
            return false;
        }
        const std::shared_ptr<Detail::DbPoolSnapshotDriver> driver =
            DbPool::Instance().GetSnapshotDriver("sqlserver");
        if (!driver)
        {
            error = "SQL Server 快照驱动未注册";
            return false;
        }

        std::string driverError;
        std::shared_ptr<Sql::Connection> connection = driver->Connect(*config, driverError);
        if (!connection)
        {
            error = "连接 SQL Server 源数据库失败：" + driverError;
            return false;
        }
        if (!driver->BeginSnapshot(*connection, driverError))
        {
            error = "开启 SQL Server 一致性快照失败：" + driverError;
            return false;
        }
        bool snapshotOpen = true;
        const auto fail = [&](std::string message) -> bool
        {
            if (snapshotOpen)
            {
                std::string ignored;
                (void)driver->EndSnapshot(*connection, false, ignored);
                snapshotOpen = false;
            }
            error = std::move(message);
            return false;
        };

        std::vector<Detail::SnapshotTable> tables;
        std::vector<std::string> warnings;
        std::vector<Detail::SnapshotObject> objects;
        if (!driver->ExtractTables(*connection, tables, warnings, driverError))
        {
            return fail("读取 SQL Server 表结构失败：" + driverError);
        }
        LogWarnings(warnings);
        if (!driver->ExtractObjects(*connection, objects, driverError))
        {
            return fail("读取 SQL Server 数据库对象失败：" + driverError);
        }
        std::stable_sort(objects.begin(), objects.end(),
                         [](const Detail::SnapshotObject& left, const Detail::SnapshotObject& right)
                         { return ObjectRank(left.kind) < ObjectRank(right.kind); });

        std::ofstream stream(std::filesystem::u8path(destination), std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            return fail("无法创建 SQL Server 备份文件");
        }
        if (!WriteText(stream,
                       "-- dbpool SQL Server logical backup\n"
                       "SET NOCOUNT ON;\n"
                       "SET XACT_ABORT ON;\n"
                       "SET ANSI_NULLS ON;\n"
                       "SET QUOTED_IDENTIFIER ON;\n"
                       "SET ANSI_PADDING ON;\n"
                       "BEGIN TRANSACTION;\nGO\n"))
        {
            return fail("写入 SQL Server 备份文件失败");
        }

        std::set<std::string> schemas;
        for (const Detail::SnapshotTable& table : tables)
        {
            if (!table.schema.empty() && table.schema != "dbo")
            {
                schemas.insert(table.schema);
            }
        }
        for (const Detail::SnapshotObject& object : objects)
        {
            if (!object.schema.empty() && object.schema != "dbo")
            {
                schemas.insert(object.schema);
            }
        }
        for (const std::string& schema : schemas)
        {
            if (!WriteText(stream, "GO\nCREATE SCHEMA " + driver->QuoteIdentifier(schema) + ";\nGO\n"))
            {
                return fail("写入 SQL Server 备份 schema 失败");
            }
        }

        for (const Detail::SnapshotTable& table : tables)
        {
            std::vector<std::string> tableWarnings;
            const std::string createTable =
                driver->BuildCreateTableSql(table, table.schema, table.name, true, tableWarnings);
            LogWarnings(tableWarnings);
            if (createTable.empty() || !WriteText(stream, createTable + "\nGO\n"))
            {
                return fail("写入 SQL Server 建表语句失败：" + table.name);
            }
        }

        for (const Detail::SnapshotTable& table : tables)
        {
            const std::string selectSql = driver->BuildDataSelectSql(table, table.schema, table.name);
            const QueryResult data = connection->Query(selectSql);
            if (!data.ok)
            {
                return fail("读取 SQL Server 表数据失败：" + table.name + "：" + data.error);
            }
            if (data.data.rows.empty())
            {
                continue;
            }
            const std::string qualified =
                (table.schema.empty() ? driver->QuoteIdentifier(table.name)
                                      : driver->QuoteIdentifier(table.schema) + "." +
                                            driver->QuoteIdentifier(table.name));
            bool hasIdentity = false;
            for (const Detail::SnapshotColumn& column : table.columns)
            {
                hasIdentity = hasIdentity || column.autoIncrement;
            }
            if (hasIdentity &&
                !WriteText(stream, "SET IDENTITY_INSERT " + qualified + " ON;\n"))
            {
                return fail("写入 IDENTITY_INSERT 语句失败：" + table.name);
            }
            constexpr std::size_t batchRows = 100;
            for (std::size_t begin = 0; begin < data.data.rows.size(); begin += batchRows)
            {
                const std::size_t end = std::min(begin + batchRows, data.data.rows.size());
                const std::string insert =
                    Detail::BuildSnapshotInsertSql(*driver, table, table.schema, table.name,
                                                   data.data.rows, begin, end, true);
                if (insert.empty() || !WriteText(stream, insert + ";\nGO\n"))
                {
                    return fail("写入 SQL Server 数据语句失败：" + table.name);
                }
            }
            if (hasIdentity &&
                !WriteText(stream, "SET IDENTITY_INSERT " + qualified + " OFF;\nGO\n"))
            {
                return fail("写入 IDENTITY_INSERT 关闭语句失败：" + table.name);
            }
        }

        std::size_t indexOrdinal = 1;
        for (const Detail::SnapshotTable& table : tables)
        {
            for (const Detail::SnapshotIndex& index : table.indexes)
            {
                std::vector<std::string> indexWarnings;
                const std::string createIndex = driver->BuildCreateIndexSql(
                    table, index, table.schema, table.name, indexOrdinal, true, indexWarnings);
                LogWarnings(indexWarnings);
                ++indexOrdinal;
                if (createIndex.empty())
                {
                    continue;
                }
                if (!WriteText(stream, createIndex + "\nGO\n"))
                {
                    return fail("写入 SQL Server 索引语句失败：" + index.name);
                }
            }
        }

        for (const Detail::SnapshotObject& object : objects)
        {
            if (object.definition.empty())
            {
                return fail("SQL Server 对象缺少定义：" + object.name);
            }
            if (!WriteText(stream, "GO\n" + object.definition + "\nGO\n"))
            {
                return fail("写入 SQL Server 对象定义失败：" + object.name);
            }
        }

        if (!WriteText(stream, "GO\nCOMMIT TRANSACTION;\nGO\n"))
        {
            return fail("写入 SQL Server 备份结尾失败");
        }
        stream.flush();
        if (!stream.good())
        {
            return fail("刷新 SQL Server 备份文件失败");
        }
        stream.close();

        if (!driver->EndSnapshot(*connection, true, driverError))
        {
            return fail("提交 SQL Server 一致性快照失败：" + driverError);
        }
        snapshotOpen = false;
        return true;
    }

    /// @brief 向 DbPool 注册 SQL Server 备份组件与快照驱动
    void Connection::RegisterBackupComponent()
    {
        DbPool::Instance().RegisterSnapshotDriver(CreateSnapshotDriver());
        DbPool::Instance().SetBackupComponent(std::make_shared<SQLServerBackupComponent>());
    }

    namespace
    {
        /// @brief SQL Server 适配组件加载时自动向 DbPool 注册备份组件
        struct SQLServerBackupRegistrar
        {
            SQLServerBackupRegistrar()
            {
                Connection::RegisterBackupComponent();
            }
        };

        const SQLServerBackupRegistrar g_sqlServerBackupRegistrar;
    } // namespace
} // namespace Sql::SQLServer
