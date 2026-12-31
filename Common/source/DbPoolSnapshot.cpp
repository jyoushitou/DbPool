/// @file        Common/source/DbPoolSnapshot.cpp
/// @brief       数据库快照驱动注册表与通用跨引擎快照引擎实现
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPoolSnapshot.h"

#include "DbPool.h"
#include "Utils.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Sql::Detail
{
    namespace
    {
        std::mutex& DriverRegistryMutex()
        {
            static std::mutex mutex;
            return mutex;
        }

        std::unordered_map<std::string, std::shared_ptr<DbPoolSnapshotDriver>>& DriverRegistry()
        {
            static std::unordered_map<std::string, std::shared_ptr<DbPoolSnapshotDriver>> drivers;
            return drivers;
        }

        struct SnapshotRetentionPolicy
        {
            std::size_t maxCount = 0;
            unsigned int retentionSeconds = 0;
        };

        std::mutex& SnapshotPolicyMutex()
        {
            static std::mutex mutex;
            return mutex;
        }

        SnapshotRetentionPolicy& SnapshotPolicyState()
        {
            static SnapshotRetentionPolicy policy;
            return policy;
        }

        /// @brief 将适配器名称规范化为小写并去掉首尾空白
        std::string NormalizeAdapterName(const std::string& name)
        {
            std::size_t begin = 0;
            std::size_t end = name.size();
            while (begin < end && std::isspace(static_cast<unsigned char>(name[begin])))
            {
                ++begin;
            }
            while (end > begin && std::isspace(static_cast<unsigned char>(name[end - 1])))
            {
                --end;
            }
            std::string normalized;
            normalized.reserve(end - begin);
            for (std::size_t i = begin; i < end; ++i)
            {
                normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(name[i]))));
            }
            return normalized;
        }

        /// @brief 生成 FNV-1a 32 位哈希，确保重启后仍能识别同一源的快照名称前缀
        std::string SourceHash(const std::string& text)
        {
            std::uint32_t hash = 2166136261u;
            for (const unsigned char value : text)
            {
                hash ^= static_cast<std::uint32_t>(value);
                hash *= 16777619u;
            }
            static const char* digits = "0123456789abcdef";
            std::string result(8, '0');
            for (int i = 7; i >= 0; --i)
            {
                result[static_cast<std::size_t>(i)] = digits[hash & 0x0fu];
                hash >>= 4;
            }
            return result;
        }

        /// @brief 生成目标名称中使用的短源标识
        std::string SourceLabel(const std::string& adapter, const std::string& sourceIdentifier)
        {
            std::string label = sourceIdentifier;
            if (adapter == "sqlite")
            {
                try
                {
                    label = std::filesystem::u8path(sourceIdentifier).filename().u8string();
                }
                catch (...)
                {
                    label = sourceIdentifier;
                }
            }

            std::string sanitized;
            sanitized.reserve(label.size());
            for (const unsigned char value : label)
            {
                if (std::isalnum(value) != 0 || value == '_')
                {
                    sanitized.push_back(static_cast<char>(value));
                }
                else
                {
                    sanitized.push_back('_');
                }
            }
            while (!sanitized.empty() && sanitized.front() == '_')
            {
                sanitized.erase(sanitized.begin());
            }
            while (!sanitized.empty() && sanitized.back() == '_')
            {
                sanitized.pop_back();
            }
            if (sanitized.empty())
            {
                sanitized = "database";
            }
            constexpr std::size_t maxLabelLength = 12;
            if (sanitized.size() > maxLabelLength)
            {
                sanitized.resize(maxLabelLength);
            }
            return sanitized;
        }

        /// @brief 生成本次快照名称的统一前缀；名称总长最多约 56 字节，可满足 PostgreSQL 63 字节限制
        std::string SnapshotPrefix(const std::string& adapter, const std::string& sourceIdentifier)
        {
            return "dbpool_bak_" + SourceLabel(adapter, sourceIdentifier) + "_" +
                   SourceHash(sourceIdentifier) + "_";
        }

        /// @brief 使用 Utils 当前时间生成快照名称时间戳，格式为 YYYYMMDD_HHMMSS_mmm
        bool SnapshotTimestamp(std::string& timestamp, std::string& error)
        {
            const std::string now = Utils::Time::getNowtimeMs();
            if (now.size() < 23 || now[4] != '-' || now[7] != '-' || now[10] != ' ' || now[13] != ':' ||
                now[16] != ':' || now[19] != '.')
            {
                error = "获取当前时间失败";
                return false;
            }
            timestamp = now.substr(0, 4) + now.substr(5, 2) + now.substr(8, 2) + "_" + now.substr(11, 2) +
                        now.substr(14, 2) + now.substr(17, 2) + "_" + now.substr(20, 3);
            return true;
        }

        /// @brief 检查前缀后的剩余部分是否为快照引擎生成的“时间戳[-序号]”
        bool LooksLikeSnapshotSuffix(const std::string& suffix)
        {
            constexpr std::size_t timestampLength = 19;
            if (suffix.size() < timestampLength)
            {
                return false;
            }
            for (std::size_t i = 0; i < timestampLength; ++i)
            {
                const bool separator = i == 8 || i == 15;
                if (separator)
                {
                    if (suffix[i] != '_')
                    {
                        return false;
                    }
                }
                else if (!std::isdigit(static_cast<unsigned char>(suffix[i])))
                {
                    return false;
                }
            }
            if (suffix.size() == timestampLength)
            {
                return true;
            }
            if (suffix.size() <= timestampLength + 1 || suffix[timestampLength] != '-')
            {
                return false;
            }
            for (std::size_t i = timestampLength + 1; i < suffix.size(); ++i)
            {
                if (!std::isdigit(static_cast<unsigned char>(suffix[i])))
                {
                    return false;
                }
            }
            return true;
        }

        /// @brief 解析快照名称中的本地时间戳，用于按保留时长清理
        bool ParseSnapshotTimestamp(const std::string& suffix, std::time_t& timestamp)
        {
            if (!LooksLikeSnapshotSuffix(suffix))
            {
                return false;
            }
            const auto number = [&suffix](std::size_t position, std::size_t length)
            {
                int value = 0;
                for (std::size_t i = 0; i < length; ++i)
                {
                    value = value * 10 + (suffix[position + i] - '0');
                }
                return value;
            };
            const int year = number(0, 4);
            const int month = number(4, 2);
            const int day = number(6, 2);
            const int hour = number(9, 2);
            const int minute = number(11, 2);
            const int second = number(13, 2);
            if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60)
            {
                return false;
            }
            std::tm local{};
            local.tm_year = year - 1900;
            local.tm_mon = month - 1;
            local.tm_mday = day;
            local.tm_hour = hour;
            local.tm_min = minute;
            local.tm_sec = second;
            local.tm_isdst = -1;
            const std::time_t value = std::mktime(&local);
            if (value == static_cast<std::time_t>(-1))
            {
                return false;
            }
            timestamp = value;
            return true;
        }

        /// @brief 生成带 schema 的标识符 SQL 片段
        std::string QualifiedName(const DbPoolSnapshotDriver& driver, const std::string& schema,
                                  const std::string& table)
        {
            std::string sql;
            if (!schema.empty())
            {
                sql += driver.QuoteIdentifier(schema);
                sql += ".";
            }
            sql += driver.QuoteIdentifier(table);
            return sql;
        }

        /// @brief 生成跨引擎跳过对象时的类型文本
        const char* ObjectKindName(SnapshotObjectKind kind)
        {
            switch (kind)
            {
            case SnapshotObjectKind::View:
                return "视图";
            case SnapshotObjectKind::Trigger:
                return "触发器";
            case SnapshotObjectKind::Procedure:
                return "存储过程";
            case SnapshotObjectKind::Function:
                return "函数";
            case SnapshotObjectKind::Event:
                return "事件";
            }
            return "对象";
        }

        /// @brief 同引擎对象创建顺序：例程 -> 视图 -> 触发器 -> 事件
        int ObjectRank(SnapshotObjectKind kind)
        {
            switch (kind)
            {
            case SnapshotObjectKind::Procedure:
            case SnapshotObjectKind::Function:
                return 0;
            case SnapshotObjectKind::View:
                return 1;
            case SnapshotObjectKind::Trigger:
                return 2;
            case SnapshotObjectKind::Event:
                return 3;
            }
            return 4;
        }

        /// @brief 生成创建目标名称，attempt 从 0 开始
        std::string CandidateName(const std::string& prefix, const std::string& timestamp, int attempt)
        {
            std::string name = prefix + timestamp;
            if (attempt > 0)
            {
                name += "-" + std::to_string(attempt);
            }
            return name;
        }
    } // namespace

    void SetSnapshotMaxCountPolicy(std::size_t maxCount)
    {
        std::lock_guard<std::mutex> lock(SnapshotPolicyMutex());
        SnapshotPolicyState().maxCount = maxCount;
    }

    void SetSnapshotRetentionSecondsPolicy(unsigned int seconds)
    {
        std::lock_guard<std::mutex> lock(SnapshotPolicyMutex());
        SnapshotPolicyState().retentionSeconds = seconds;
    }

    std::pair<std::size_t, unsigned int> GetSnapshotRetentionPolicy()
    {
        std::lock_guard<std::mutex> lock(SnapshotPolicyMutex());
        return {SnapshotPolicyState().maxCount, SnapshotPolicyState().retentionSeconds};
    }

    void RegisterSnapshotDriver(std::shared_ptr<DbPoolSnapshotDriver> driver)
    {
        if (!driver)
        {
            return;
        }
        const std::string name = NormalizeAdapterName(driver->Name());
        if (name.empty())
        {
            return;
        }
        std::lock_guard<std::mutex> lock(DriverRegistryMutex());
        DriverRegistry()[name] = std::move(driver);
    }

    std::shared_ptr<DbPoolSnapshotDriver> FindSnapshotDriver(const std::string& name)
    {
        const std::string normalized = NormalizeAdapterName(name);
        std::lock_guard<std::mutex> lock(DriverRegistryMutex());
        const auto found = DriverRegistry().find(normalized);
        if (found == DriverRegistry().end())
        {
            return nullptr;
        }
        return found->second;
    }

    bool RemoveSnapshotDriverRegistration(const std::string& name)
    {
        const std::string normalized = NormalizeAdapterName(name);
        std::lock_guard<std::mutex> lock(DriverRegistryMutex());
        return DriverRegistry().erase(normalized) != 0;
    }

    std::vector<std::string> ListSnapshotDrivers()
    {
        std::lock_guard<std::mutex> lock(DriverRegistryMutex());
        std::vector<std::string> names;
        names.reserve(DriverRegistry().size());
        for (const auto& entry : DriverRegistry())
        {
            names.push_back(entry.first);
        }
        std::sort(names.begin(), names.end());
        return names;
    }

    std::string BuildSnapshotInsertSql(const DbPoolSnapshotDriver& targetDriver, const SnapshotTable& sourceTable,
                                       const std::string& targetSchema, const std::string& targetTable,
                                       const std::vector<QueryRow>& rows, std::size_t begin, std::size_t end,
                                       bool sameEngine)
    {
        if (sourceTable.columns.empty() || begin >= end || end > rows.size())
        {
            return {};
        }

        std::string sql = "INSERT INTO " + QualifiedName(targetDriver, targetSchema, targetTable) + " (";
        for (std::size_t i = 0; i < sourceTable.columns.size(); ++i)
        {
            if (i > 0)
            {
                sql += ", ";
            }
            sql += targetDriver.QuoteIdentifier(sourceTable.columns[i].name);
        }
        sql += ") VALUES ";

        for (std::size_t rowIndex = begin; rowIndex < end; ++rowIndex)
        {
            const QueryRow& row = rows[rowIndex];
            if (row.size() != sourceTable.columns.size())
            {
                return {};
            }
            if (rowIndex > begin)
            {
                sql += ", ";
            }
            sql += "(";
            for (std::size_t columnIndex = 0; columnIndex < sourceTable.columns.size(); ++columnIndex)
            {
                if (columnIndex > 0)
                {
                    sql += ", ";
                }
                const std::string* value = row[columnIndex].has_value() ? &(*row[columnIndex]) : nullptr;
                std::string literal;
                if (!targetDriver.QuoteValueForSnapshot(sourceTable.columns[columnIndex], value, sameEngine,
                                                        literal) ||
                    literal.empty())
                {
                    return {};
                }
                sql += literal;
            }
            sql += ")";
        }
        return sql;
    }

    bool RunDatabaseSnapshot(const std::string& sourceAdapterName, const DbPoolBackupSource& source,
                             const DbPoolBackupConfig& config, std::string& output,
                             std::vector<std::string>& warnings, std::string& error)
    {
        output.clear();
        warnings.clear();
        error.clear();

        const std::string sourceAdapter = NormalizeAdapterName(sourceAdapterName);
        const std::string targetAdapter = NormalizeAdapterName(config.targetDatabaseType);
        if (targetAdapter.empty())
        {
            error = "数据库快照备份未配置目标数据库类型（targetDatabaseType）";
            return false;
        }
        if (!config.targetConnectionConfig.has_value())
        {
            error = "数据库快照备份未配置目标数据库连接（targetConnectionConfig）";
            return false;
        }
        if (sourceAdapter.empty())
        {
            error = "当前备份组件没有可用的数据库快照源适配器";
            return false;
        }

        const std::shared_ptr<DbPoolSnapshotDriver> sourceDriver = FindSnapshotDriver(sourceAdapter);
        if (!sourceDriver)
        {
            error = "未注册数据库快照源适配器：" + sourceAdapter;
            return false;
        }
        const std::shared_ptr<DbPoolSnapshotDriver> targetDriver = FindSnapshotDriver(targetAdapter);
        if (!targetDriver)
        {
            error = "未注册数据库快照目标适配器：" + targetAdapter +
                    "；请加载并注册对应的数据库适配组件";
            return false;
        }

        std::string driverError;
        if (!sourceDriver->ValidateConfig(source.connectionConfig, driverError))
        {
            error = "数据库快照源连接配置无效：" + driverError;
            return false;
        }
        if (!targetDriver->ValidateConfig(config.targetConnectionConfig, driverError))
        {
            error = "数据库快照目标连接配置无效：" + driverError;
            return false;
        }
        if (sourceAdapter == targetAdapter &&
            targetDriver->IsSameSourceAndTarget(source.connectionConfig, config.targetConnectionConfig))
        {
            error = "数据库快照目标与源数据库是同一服务器或同一存储，无法保证源数据库服务器故障后数据仍存在；"
                    "请配置独立的数据源/服务器";
            return false;
        }

        std::string timestamp;
        if (!SnapshotTimestamp(timestamp, error))
        {
            return false;
        }
        const std::string sourceIdentifier = source.identifier.empty() ? std::string("database") : source.identifier;
        const std::string prefix = SnapshotPrefix(sourceAdapter, sourceIdentifier);
        if (prefix.size() + timestamp.size() + 5 > targetDriver->MaxIdentifierLength())
        {
            error = "数据库快照目标名称超过目标适配器的标识符长度限制";
            return false;
        }

        std::shared_ptr<Connection> sourceConnection;
        std::shared_ptr<Connection> targetConnection;
        bool sourceBegun = false;
        bool targetCreated = false;
        std::string targetName;
        std::string cleanupError;

        auto cleanup = [&]()
        {
            cleanupError.clear();
            if (sourceBegun && sourceConnection)
            {
                try
                {
                    std::string rollbackError;
                    (void)sourceDriver->EndSnapshot(*sourceConnection, false, rollbackError);
                }
                catch (...)
                {
                }
                sourceBegun = false;
            }
            if (targetCreated)
            {
                targetConnection.reset();
                try
                {
                    std::string dropError;
                    if (!targetDriver->DropSnapshot(config.targetConnectionConfig, targetName, dropError))
                    {
                        cleanupError = dropError.empty() ? std::string("删除目标快照失败") : dropError;
                    }
                }
                catch (const std::exception& ex)
                {
                    cleanupError = ex.what();
                }
                catch (...)
                {
                    cleanupError = "删除目标快照时发生未知异常";
                }
                targetCreated = false;
            }
        };

        auto fail = [&](std::string message) -> bool
        {
            cleanup();
            if (!cleanupError.empty())
            {
                message += "；清理目标快照失败：" + cleanupError;
            }
            error = std::move(message);
            return false;
        };

        try
        {
            sourceConnection = sourceDriver->Connect(source.connectionConfig, driverError);
            if (!sourceConnection)
            {
                return fail("连接源数据库失败：" + driverError);
            }
            if (!sourceDriver->BeginSnapshot(*sourceConnection, driverError))
            {
                return fail("开启源数据库一致性快照失败：" + driverError);
            }
            sourceBegun = true;

            std::vector<SnapshotTable> tables;
            if (!sourceDriver->ExtractTables(*sourceConnection, tables, warnings, driverError))
            {
                return fail("读取源数据库表结构失败：" + driverError);
            }

            const bool sameEngine = sourceAdapter == targetAdapter;
            std::vector<SnapshotObject> objects;
            std::string objectError;
            const bool objectsRead = sourceDriver->ExtractObjects(*sourceConnection, objects, objectError);
            if (!objectsRead)
            {
                if (sameEngine)
                {
                    return fail("读取源数据库额外对象失败：" + objectError);
                }
                warnings.push_back("无法枚举源数据库视图/触发器/例程等对象，已跳过：" + objectError);
            }

            if (sameEngine)
            {
                std::stable_sort(objects.begin(), objects.end(),
                                 [](const SnapshotObject& left, const SnapshotObject& right)
                                 { return ObjectRank(left.kind) < ObjectRank(right.kind); });
            }
            else
            {
                for (const SnapshotObject& object : objects)
                {
                    const std::string label =
                        object.schema.empty() ? object.name : (object.schema + "." + object.name);
                    warnings.push_back(std::string("跨引擎数据库快照跳过") + ObjectKindName(object.kind) + " " + label +
                                       "：无法保证自动转换后可直接运行");
                }
            }

            SnapshotCreateResult createResult = SnapshotCreateResult::Failed;
            for (int attempt = 0; attempt < 1000; ++attempt)
            {
                targetName = CandidateName(prefix, timestamp, attempt);
                std::string createError;
                targetConnection.reset();
                createResult = targetDriver->CreateSnapshot(config.targetConnectionConfig, targetName,
                                                            targetConnection, output, createError);
                if (createResult == SnapshotCreateResult::Success)
                {
                    targetCreated = true;
                    break;
                }
                if (createResult == SnapshotCreateResult::AlreadyExists)
                {
                    continue;
                }
                driverError = createError;
                break;
            }
            if (createResult != SnapshotCreateResult::Success)
            {
                return fail("创建目标数据库快照失败：" +
                            (driverError.empty() ? std::string("无法生成唯一目标名称") : driverError));
            }
            if (!targetConnection || output.empty())
            {
                return fail("目标数据库快照创建后未返回有效连接或输出位置");
            }

            struct MappedTable
            {
                std::size_t sourceIndex = 0;
                std::string schema;
                std::string name;
            };
            std::vector<MappedTable> mappedTables;
            mappedTables.reserve(tables.size());
            std::set<std::pair<std::string, std::string>> usedTables;
            std::set<std::string> schemas;
            const std::string defaultSchema = targetDriver->TargetDefaultSchema();
            const bool supportsSchemas = targetDriver->TargetSupportsSchemas();
            for (std::size_t i = 0; i < tables.size(); ++i)
            {
                const SnapshotTable& table = tables[i];
                MappedTable mapped;
                mapped.sourceIndex = i;
                if (supportsSchemas)
                {
                    mapped.schema = table.schema.empty() ? defaultSchema : table.schema;
                }
                else if (!table.schema.empty())
                {
                    mapped.name = table.schema + "__" + table.name;
                }
                else
                {
                    mapped.name = table.name;
                }
                if (supportsSchemas)
                {
                    mapped.name = table.name;
                }
                if (mapped.schema.size() > targetDriver->MaxIdentifierLength() ||
                    mapped.name.size() > targetDriver->MaxIdentifierLength())
                {
                    return fail("目标表名或 schema 超过目标适配器的标识符长度限制：" +
                                (mapped.schema.empty() ? mapped.name : mapped.schema + "." + mapped.name));
                }
                for (const SnapshotColumn& column : table.columns)
                {
                    if (column.name.size() > targetDriver->MaxIdentifierLength())
                    {
                        return fail("目标列名超过目标适配器的标识符长度限制：" + column.name);
                    }
                }
                if (!usedTables.insert({mapped.schema, mapped.name}).second)
                {
                    return fail("跨引擎/跨 schema 映射后出现重复的目标表名：" +
                                (mapped.schema.empty() ? mapped.name : mapped.schema + "." + mapped.name));
                }
                if (supportsSchemas && !mapped.schema.empty() && mapped.schema != defaultSchema)
                {
                    schemas.insert(mapped.schema);
                }
                mappedTables.push_back(std::move(mapped));
            }
            if (sameEngine)
            {
                for (const SnapshotObject& object : objects)
                {
                    if (supportsSchemas && !object.schema.empty() && object.schema != defaultSchema)
                    {
                        schemas.insert(object.schema);
                    }
                }
            }

            auto executeTarget = [&](const std::string& sql, const std::string& what, std::string& message) -> bool
            {
                if (sql.empty())
                {
                    message = what + "：生成的 SQL 为空";
                    return false;
                }
                const QueryResult result = targetConnection->Query(sql);
                if (!result.ok)
                {
                    message = what + "：" + (result.error.empty() ? std::string("执行失败") : result.error);
                    return false;
                }
                return true;
            };

            for (const std::string& schema : schemas)
            {
                const std::string createSchema = targetDriver->BuildCreateSchemaSql(schema);
                if (createSchema.empty())
                {
                    continue;
                }
                std::string execError;
                if (!executeTarget(createSchema, "创建目标 schema 失败", execError))
                {
                    return fail(execError);
                }
            }

            for (const MappedTable& mapped : mappedTables)
            {
                const SnapshotTable& table = tables[mapped.sourceIndex];
                std::vector<std::string> tableWarnings;
                const std::string createTable = targetDriver->BuildCreateTableSql(
                    table, mapped.schema, mapped.name, sameEngine, tableWarnings);
                warnings.insert(warnings.end(), tableWarnings.begin(), tableWarnings.end());
                std::string execError;
                if (!executeTarget(createTable, "创建目标表失败：" + table.name, execError))
                {
                    return fail(execError);
                }
            }

            for (const MappedTable& mapped : mappedTables)
            {
                const SnapshotTable& table = tables[mapped.sourceIndex];
                const std::string selectSql = sourceDriver->BuildDataSelectSql(table, table.schema, table.name);
                if (selectSql.empty())
                {
                    return fail("生成源表数据查询失败：" + table.name);
                }
                const QueryResult data = sourceConnection->Query(selectSql);
                if (!data.ok)
                {
                    return fail("读取源表数据失败：" + table.name + "：" + data.error);
                }
                if (data.data.rows.empty())
                {
                    continue;
                }

                if (!targetDriver->BeginTableLoad(*targetConnection, mapped.schema, mapped.name, table, driverError))
                {
                    return fail("准备写入目标表失败：" + mapped.name + "：" + driverError);
                }

                constexpr std::size_t maxRowsPerBatch = 100;
                constexpr std::size_t maxSqlBytes = 512 * 1024;
                std::size_t begin = 0;
                while (begin < data.data.rows.size())
                {
                    std::size_t end = std::min(begin + maxRowsPerBatch, data.data.rows.size());
                    std::string insertSql;
                    while (true)
                    {
                        insertSql = BuildSnapshotInsertSql(*targetDriver, table, mapped.schema, mapped.name,
                                                           data.data.rows, begin, end, sameEngine);
                        if (!insertSql.empty() && insertSql.size() <= maxSqlBytes)
                        {
                            break;
                        }
                        if (end == begin + 1)
                        {
                            break;
                        }
                        end = begin + (end - begin) / 2;
                    }
                    if (insertSql.empty())
                    {
                        return fail("生成目标表数据 INSERT 失败（存在无法映射的值）：" + mapped.name);
                    }
                    std::string execError;
                    if (!executeTarget(insertSql, "写入目标表数据失败：" + mapped.name, execError))
                    {
                        return fail(execError);
                    }
                    begin = end;
                }

                if (!targetDriver->EndTableLoad(*targetConnection, mapped.schema, mapped.name, table, driverError))
                {
                    return fail("完成目标表数据写入失败：" + mapped.name + "：" + driverError);
                }
            }

            std::size_t indexOrdinal = 1;
            for (const MappedTable& mapped : mappedTables)
            {
                const SnapshotTable& table = tables[mapped.sourceIndex];
                for (const SnapshotIndex& index : table.indexes)
                {
                    std::string execError;
                    std::vector<std::string> indexWarnings;
                    const std::string createIndex =
                        targetDriver->BuildCreateIndexSql(table, index, mapped.schema, mapped.name, indexOrdinal,
                                                          sameEngine, indexWarnings);
                    warnings.insert(warnings.end(), indexWarnings.begin(), indexWarnings.end());
                    if (createIndex.empty())
                    {
                        if (indexWarnings.empty())
                        {
                            warnings.push_back("目标数据库无法映射索引 " + index.name + "（表 " +
                                               mapped.name + "），已跳过");
                        }
                        ++indexOrdinal;
                        continue;
                    }
                    if (!executeTarget(createIndex, "创建目标索引失败：" + mapped.name, execError))
                    {
                        return fail(execError);
                    }
                    ++indexOrdinal;
                }
            }

            if (sameEngine)
            {
                std::vector<SnapshotObject> pending;
                pending.reserve(objects.size());
                for (const SnapshotObject& object : objects)
                {
                    if (object.definition.empty())
                    {
                        return fail("源数据库对象缺少定义：" + object.name);
                    }
                    pending.push_back(object);
                }
                std::string lastObjectError;
                while (!pending.empty())
                {
                    bool progressed = false;
                    std::vector<SnapshotObject> remaining;
                    for (const SnapshotObject& object : pending)
                    {
                        const QueryResult result = targetConnection->Query(object.definition);
                        if (result.ok)
                        {
                            progressed = true;
                        }
                        else
                        {
                            lastObjectError = (object.schema.empty() ? object.name : object.schema + "." + object.name) +
                                              "：" + result.error;
                            remaining.push_back(object);
                        }
                    }
                    if (!progressed)
                    {
                        return fail("复制同引擎数据库对象失败：" + lastObjectError);
                    }
                    pending = std::move(remaining);
                }
            }

            if (!sourceDriver->EndSnapshot(*sourceConnection, true, driverError))
            {
                return fail("提交源数据库一致性快照失败：" + driverError);
            }
            sourceBegun = false;
            targetConnection.reset();
            targetCreated = false;

            const std::pair<std::size_t, unsigned int> retentionPolicy = GetSnapshotRetentionPolicy();
            const std::size_t configuredMaxCount = config.maxBackups;
            const std::size_t globalMaxCount = retentionPolicy.first;
            const std::size_t effectiveMaxCount =
                configuredMaxCount > 0 && globalMaxCount > 0
                    ? std::min(configuredMaxCount, globalMaxCount)
                    : (configuredMaxCount > 0 ? configuredMaxCount : globalMaxCount);
            const unsigned int retentionSeconds = retentionPolicy.second;
            if (effectiveMaxCount > 0 || retentionSeconds > 0)
            {
                try
                {
                    std::vector<std::string> names;
                    std::string pruneError;
                    if (!targetDriver->ListSnapshots(config.targetConnectionConfig, names, pruneError))
                    {
                        warnings.push_back("清理旧数据库快照失败（无法列出目标快照）：" + pruneError);
                    }
                    else
                    {
                        std::vector<std::string> matching;
                        for (const std::string& name : names)
                        {
                            if (name.compare(0, prefix.size(), prefix) == 0 &&
                                name.size() > prefix.size() &&
                                LooksLikeSnapshotSuffix(name.substr(prefix.size())))
                            {
                                matching.push_back(name);
                            }
                        }
                        std::sort(matching.begin(), matching.end());
                        bool dropFailed = false;
                        const auto dropOne = [&](const std::string& victimName) -> bool
                        {
                            std::string dropError;
                            bool dropped = false;
                            try
                            {
                                dropped = targetDriver->DropSnapshot(config.targetConnectionConfig, victimName,
                                                                    dropError);
                            }
                            catch (const std::exception& ex)
                            {
                                dropError = ex.what();
                            }
                            catch (...)
                            {
                                dropError = "删除旧数据库快照时发生未知异常";
                            }
                            if (!dropped)
                            {
                                warnings.push_back("清理旧数据库快照失败：" + victimName + "：" + dropError);
                                dropFailed = true;
                                return false;
                            }
                            return true;
                        };

                        if (retentionSeconds > 0)
                        {
                            const std::time_t now = std::time(nullptr);
                            if (now == static_cast<std::time_t>(-1))
                            {
                                warnings.push_back("按保留时长清理旧数据库快照失败：获取当前时间失败");
                            }
                            else
                            {
                                for (auto it = matching.begin(); it != matching.end();)
                                {
                                    if (*it == targetName)
                                    {
                                        ++it;
                                        continue;
                                    }
                                    std::time_t created = 0;
                                    if (ParseSnapshotTimestamp(it->substr(prefix.size()), created) && now > created &&
                                        static_cast<unsigned long long>(now - created) >=
                                            static_cast<unsigned long long>(retentionSeconds))
                                    {
                                        if (!dropOne(*it))
                                        {
                                            break;
                                        }
                                        it = matching.erase(it);
                                        continue;
                                    }
                                    ++it;
                                }
                            }
                        }

                        while (!dropFailed && effectiveMaxCount > 0 && matching.size() > effectiveMaxCount)
                        {
                            auto victim = matching.begin();
                            if (*victim == targetName)
                            {
                                ++victim;
                                if (victim == matching.end())
                                {
                                    break;
                                }
                            }
                            const std::string victimName = *victim;
                            if (!dropOne(victimName))
                            {
                                break;
                            }
                            matching.erase(victim);
                        }
                    }
                }
                catch (const std::exception& ex)
                {
                    warnings.push_back(std::string("清理旧数据库快照时发生异常：") + ex.what());
                }
                catch (...)
                {
                    warnings.push_back("清理旧数据库快照时发生未知异常");
                }
            }
            return true;
        }
        catch (const std::exception& ex)
        {
            return fail(std::string("数据库快照备份过程中发生异常：") + ex.what());
        }
        catch (...)
        {
            return fail("数据库快照备份过程中发生未知异常");
        }
    }
} // namespace Sql::Detail

namespace Sql
{
    void DbPool::RegisterSnapshotDriver(std::shared_ptr<Detail::DbPoolSnapshotDriver> driver)
    {
        Detail::RegisterSnapshotDriver(std::move(driver));
    }

    std::shared_ptr<Detail::DbPoolSnapshotDriver> DbPool::GetSnapshotDriver(const std::string& name) const
    {
        return Detail::FindSnapshotDriver(name);
    }

    bool DbPool::RemoveSnapshotDriver(const std::string& name)
    {
        return Detail::RemoveSnapshotDriverRegistration(name);
    }

    std::vector<std::string> DbPool::GetSnapshotDriverNames() const
    {
        return Detail::ListSnapshotDrivers();
    }

    void DbPool::SetSnapshotMaxCount(std::size_t maxCount)
    {
        Detail::SetSnapshotMaxCountPolicy(maxCount);
    }

    void DbPool::SetSnapshotRetentionSeconds(unsigned int seconds)
    {
        Detail::SetSnapshotRetentionSecondsPolicy(seconds);
    }
} // namespace Sql
