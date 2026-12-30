/// @file        sqlserver_backup_smoke.cpp
/// @brief       SQL Server 备份冒烟测试：注册、SQL 生成、Unicode 与逻辑脚本（不需要真实 SQL Server）
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "DbPoolSnapshot.h"
#include "SQLServer_Backup.h"
#include "SQLServer_Connection.h"

#include <algorithm>
#include <any>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace
{
    namespace fs = std::filesystem;

    int Fail(const std::string& what)
    {
        std::printf("dbpool sqlserver backup smoke test FAILED: %s\n", what.c_str());
        return 1;
    }

    std::string ReadFile(const fs::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            return {};
        }
        std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        return content;
    }

    class FakeConnection final : public Sql::Connection
    {
    public:
        FakeConnection() : Sql::Connection(false)
        {
            Connecting = true;
        }

        void Close() noexcept override
        {
            Connecting = false;
        }

        bool Ping() override
        {
            return true;
        }

    protected:
        bool QuoteValue(const Sql::DbValue& value, std::string& out) const override
        {
            if (!value.has_value())
            {
                out = "NULL";
            }
            else
            {
                out = "'" + *value + "'";
            }
            return true;
        }

        Sql::QueryResult QueryImpl(const std::string&) override
        {
            Sql::QueryResult result;
            Sql::QueryRow first;
            first.emplace_back("1");
            first.emplace_back("中文");
            first.emplace_back("00FF10");
            first.emplace_back("1");
            first.emplace_back("12.50");
            first.emplace_back("2026-01-02 03:04:05");
            result.data.rows.push_back(std::move(first));
            Sql::QueryRow second;
            second.emplace_back("2");
            second.emplace_back("O'Brien");
            second.emplace_back("");
            second.emplace_back("0");
            second.emplace_back(std::nullopt);
            second.emplace_back(std::nullopt);
            result.data.rows.push_back(std::move(second));
            result.ok = true;
            result.status = Sql::QueryStatus::Success;
            return result;
        }

        bool QueryNoReturnImpl(const std::string&) override
        {
            return true;
        }

        bool QueryTableNames(std::vector<std::string>& names) override
        {
            names.clear();
            return true;
        }
    };

    class FakeDriver final : public Sql::Detail::DbPoolSnapshotDriver
    {
    public:
        explicit FakeDriver(std::shared_ptr<Sql::Detail::DbPoolSnapshotDriver> real) : real_(std::move(real))
        {
        }

        std::string Name() const override
        {
            return "sqlserver";
        }

        bool ValidateConfig(const std::any&, std::string&) const override
        {
            return true;
        }

        std::shared_ptr<Sql::Connection> Connect(const std::any&, std::string&) const override
        {
            return std::make_shared<FakeConnection>();
        }

        bool IsSameSourceAndTarget(const std::any&, const std::any&) const override
        {
            return false;
        }

        bool BeginSnapshot(Sql::Connection&, std::string&) const override
        {
            return true;
        }

        bool EndSnapshot(Sql::Connection&, bool, std::string&) const override
        {
            return true;
        }

        bool ExtractTables(Sql::Connection&, std::vector<Sql::Detail::SnapshotTable>& tables,
                           std::vector<std::string>&, std::string&) const override
        {
            tables.clear();
            Sql::Detail::SnapshotTable table;
            table.schema = "dbo";
            table.name = "users";
            Sql::Detail::SnapshotColumn id;
            id.name = "id";
            id.type = Sql::DbType::Int64;
            id.nativeType = "bigint";
            id.nullable = false;
            id.primaryKey = true;
            id.autoIncrement = true;
            table.columns.push_back(id);
            Sql::Detail::SnapshotColumn name;
            name.name = "name";
            name.type = Sql::DbType::String;
            name.nativeType = "nvarchar(50)";
            name.length = 50;
            name.nullable = false;
            table.columns.push_back(name);
            Sql::Detail::SnapshotColumn payload;
            payload.name = "payload";
            payload.type = Sql::DbType::Binary;
            payload.nativeType = "varbinary(max)";
            table.columns.push_back(payload);
            Sql::Detail::SnapshotColumn active;
            active.name = "active";
            active.type = Sql::DbType::Boolean;
            active.nativeType = "bit";
            active.nullable = false;
            table.columns.push_back(active);
            Sql::Detail::SnapshotColumn price;
            price.name = "price";
            price.type = Sql::DbType::Decimal;
            price.nativeType = "decimal(10,2)";
            price.precision = 10;
            price.scale = 2;
            price.hasDefault = true;
            price.defaultValue.value = 1.25;
            table.columns.push_back(price);
            Sql::Detail::SnapshotColumn created;
            created.name = "created_at";
            created.type = Sql::DbType::DateTime;
            created.nativeType = "datetime2(7)";
            created.hasDefault = true;
            created.defaultIsExpression = true;
            created.defaultExpression = "getdate()";
            table.columns.push_back(created);
            table.primaryKey.push_back("id");
            Sql::Detail::SnapshotUniqueKey uniqueKey;
            uniqueKey.name = "UQ_users_name";
            uniqueKey.columns.push_back("name");
            table.uniqueKeys.push_back(uniqueKey);
            Sql::Detail::SnapshotIndex index;
            index.name = "IX_users_active";
            index.columns.push_back("active");
            table.indexes.push_back(index);
            tables.push_back(std::move(table));
            return true;
        }

        bool ExtractObjects(Sql::Connection&, std::vector<Sql::Detail::SnapshotObject>& objects,
                            std::string&) const override
        {
            Sql::Detail::SnapshotObject view;
            view.kind = Sql::Detail::SnapshotObjectKind::View;
            view.schema = "dbo";
            view.name = "v_users";
            view.definition = "CREATE VIEW [dbo].[v_users] AS SELECT [id], [name] FROM [dbo].[users];";
            objects.push_back(std::move(view));
            return true;
        }

        std::string BuildDataSelectSql(const Sql::Detail::SnapshotTable&, const std::string&,
                                       const std::string&) const override
        {
            return "SELECT fake";
        }

        std::string QuoteIdentifier(const std::string& identifier) const override
        {
            return real_->QuoteIdentifier(identifier);
        }

        bool TargetSupportsSchemas() const override
        {
            return true;
        }

        std::string TargetDefaultSchema() const override
        {
            return "dbo";
        }

        std::string BuildCreateSchemaSql(const std::string& schema) const override
        {
            return real_->BuildCreateSchemaSql(schema);
        }

        std::size_t MaxIdentifierLength() const override
        {
            return real_->MaxIdentifierLength();
        }

        std::string BuildCreateTableSql(const Sql::Detail::SnapshotTable& table, const std::string& schema,
                                        const std::string& target, bool sameEngine,
                                        std::vector<std::string>& warnings) const override
        {
            return real_->BuildCreateTableSql(table, schema, target, sameEngine, warnings);
        }

        std::string BuildCreateIndexSql(const Sql::Detail::SnapshotTable& table,
                                        const Sql::Detail::SnapshotIndex& index, const std::string& schema,
                                        const std::string& target, std::size_t ordinal, bool sameEngine,
                                        std::vector<std::string>& warnings) const override
        {
            return real_->BuildCreateIndexSql(table, index, schema, target, ordinal, sameEngine, warnings);
        }

        bool QuoteValueForSnapshot(const Sql::Detail::SnapshotColumn& column, const std::string* value,
                                   bool sameEngine, std::string& output) const override
        {
            return real_->QuoteValueForSnapshot(column, value, sameEngine, output);
        }

        bool BeginTableLoad(Sql::Connection&, const std::string&, const std::string&,
                            const Sql::Detail::SnapshotTable&, std::string&) const override
        {
            return true;
        }

        bool EndTableLoad(Sql::Connection&, const std::string&, const std::string&,
                          const Sql::Detail::SnapshotTable&, std::string&) const override
        {
            return true;
        }

        Sql::Detail::SnapshotCreateResult CreateSnapshot(const std::any&, const std::string&,
                                                          std::shared_ptr<Sql::Connection>&, std::string&,
                                                          std::string&) const override
        {
            return Sql::Detail::SnapshotCreateResult::Failed;
        }

        bool ListSnapshots(const std::any&, std::vector<std::string>&, std::string&) const override
        {
            return false;
        }

        bool DropSnapshot(const std::any&, const std::string&, std::string&) const override
        {
            return false;
        }

    private:
        std::shared_ptr<Sql::Detail::DbPoolSnapshotDriver> real_;
    };
} // namespace

int main()
{
    Sql::DbPool& pool = Sql::DbPool::Instance();
    Sql::SQLServer::Connection::RegisterBackupComponent();
    bool registered = false;
    try
    {
        registered = pool.StartBackup(Sql::DbPoolBackupConfig{}) == Sql::DbPoolResult::NotInitialized;
    }
    catch (const std::runtime_error&)
    {
        registered = false;
    }
    if (!registered)
    {
        return Fail("SQL Server 备份组件未注册");
    }

    const std::shared_ptr<Sql::Detail::DbPoolSnapshotDriver> realDriver =
        pool.GetSnapshotDriver("SQLSERVER");
    if (!realDriver)
    {
        return Fail("SQL Server 快照驱动未注册");
    }
    const std::vector<std::string> driverNames = pool.GetSnapshotDriverNames();
    if (std::find(driverNames.begin(), driverNames.end(), "sqlserver") == driverNames.end())
    {
        return Fail("DbPool 快照驱动名称列表不正确");
    }
    if (pool.RemoveSnapshotDriver("missing_snapshot_driver"))
    {
        return Fail("移除不存在的快照驱动应返回 false");
    }

    Sql::Detail::SnapshotTable synthetic;
    synthetic.name = "t";
    Sql::Detail::SnapshotColumn column;
    column.name = "name";
    column.type = Sql::DbType::String;
    column.length = 50;
    synthetic.columns.push_back(column);
    std::string quoted;
    std::string unicodeValue = "中文";
    if (!realDriver->QuoteValueForSnapshot(column, &unicodeValue, false, quoted) ||
        quoted.find("2d4e8765") == std::string::npos ||
        quoted.find("CAST(CONVERT(NVARCHAR(MAX), 0x") == std::string::npos)
    {
        std::printf("SQL Server quoted value: %s\n", quoted.c_str());
        return Fail("SQL Server Unicode 字面量生成不正确");
    }
    std::vector<std::string> warnings;
    const std::string ddl = realDriver->BuildCreateTableSql(synthetic, "dbo", "t", false, warnings);
    if (ddl.find("[nvarchar](50)") == std::string::npos && ddl.find("NVARCHAR(50)") == std::string::npos)
    {
        return Fail("SQL Server 建表语句未按目标长度生成");
    }

    Sql::SQLServer::Config config;
    config.database = "fake_db";
    Sql::SQLServer::SQLServerBackupComponent component;
    Sql::DbPoolBackupSource source;
    std::string error;
    if (!component.ResolveSource(std::any(config), source, error) || error.empty() && source.identifier != "fake_db")
    {
        return Fail("SQL Server 备份源解析失败");
    }
    if (component.ResolveSource(std::any{42}, source, error) || error.empty())
    {
        return Fail("非 SQL Server 配置应被拒绝");
    }
    if (!component.ResolveSource(std::any(config), source, error))
    {
        return Fail("SQL Server 配置解析失败");
    }

    const std::shared_ptr<Sql::Detail::DbPoolSnapshotDriver> fakeDriver =
        std::make_shared<FakeDriver>(realDriver);
    pool.RegisterSnapshotDriver(fakeDriver);
    if (pool.GetSnapshotDriver("sqlserver") != fakeDriver)
    {
        return Fail("DbPool 替换快照驱动失败");
    }
    if (!pool.RemoveSnapshotDriver("SQLSERVER") || pool.GetSnapshotDriver("sqlserver"))
    {
        return Fail("DbPool 移除快照驱动失败");
    }
    pool.RegisterSnapshotDriver(fakeDriver);
    if (pool.GetSnapshotDriver("sqlserver") != fakeDriver)
    {
        return Fail("DbPool 重新注册快照驱动失败");
    }
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path backupDir = fs::current_path() / ("dbpool_sqlserver_backup_smoke_" + std::to_string(suffix));
    std::error_code cleanupError;
    fs::remove_all(backupDir, cleanupError);
    Sql::DbPoolBackupConfig backupConfig;
    backupConfig.backupDirectory = backupDir.u8string();
    Sql::DbPoolBackupReport report;
    if (!component.Backup(source, backupConfig, report, error) || report.fileOutput.empty())
    {
        std::printf("SQL Server backup error: %s\n", error.c_str());
        return Fail("SQL Server 文件备份失败");
    }
    const std::string script = ReadFile(fs::u8path(report.fileOutput));
    if (script.find("BEGIN TRANSACTION;") == std::string::npos ||
        script.find("COMMIT TRANSACTION;") == std::string::npos ||
        script.find("CREATE TABLE [dbo].[users]") == std::string::npos ||
        script.find("SET IDENTITY_INSERT [dbo].[users] ON;") == std::string::npos ||
        script.find("SET IDENTITY_INSERT [dbo].[users] OFF;") == std::string::npos ||
        script.find("2d4e8765") == std::string::npos ||
        script.find("CREATE INDEX [dbpool_ix_1] ON [dbo].[users]") == std::string::npos ||
        script.find("CREATE VIEW [dbo].[v_users]") == std::string::npos ||
        script.find("DEFAULT getdate()") == std::string::npos ||
        script.find("DEFAULT 1.25") == std::string::npos)
    {
        return Fail("SQL Server 备份脚本内容不完整");
    }
    Sql::SQLServer::Connection::RegisterBackupComponent();
    fs::remove_all(backupDir, cleanupError);
    std::printf("dbpool sqlserver backup smoke test passed\n");
    return 0;
}
