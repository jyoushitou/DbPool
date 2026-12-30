/// @file        SQLite/source/SQLite_Snapshot.cpp
/// @brief       SQLite 数据库快照驱动：读取表结构、数据与同引擎对象，并写入独立快照文件
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "SQLite_Snapshot.h"

#include "SQLite_Connection.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace Sql::SQLite
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string Trim(const std::string& text)
        {
            std::size_t begin = 0;
            std::size_t end = text.size();
            while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
            {
                ++begin;
            }
            while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
            {
                --end;
            }
            return text.substr(begin, end - begin);
        }

        std::string Upper(std::string text)
        {
            for (char& value : text)
            {
                value = static_cast<char>(std::toupper(static_cast<unsigned char>(value)));
            }
            return text;
        }

        bool ParseSignedInteger(const std::string& text, int& consumed)
        {
            if (text.empty())
            {
                return false;
            }
            errno = 0;
            char* end = nullptr;
            (void)std::strtoll(text.c_str(), &end, 10);
            if (end == text.c_str() || errno == ERANGE)
            {
                return false;
            }
            consumed = static_cast<int>(end - text.c_str());
            return consumed == static_cast<int>(text.size());
        }

        bool ParseUnsignedInteger(const std::string& text, int& consumed)
        {
            if (text.empty() || text[0] == '-')
            {
                return false;
            }
            errno = 0;
            char* end = nullptr;
            (void)std::strtoull(text.c_str(), &end, 10);
            if (end == text.c_str() || errno == ERANGE)
            {
                return false;
            }
            consumed = static_cast<int>(end - text.c_str());
            return consumed == static_cast<int>(text.size());
        }

        bool ParseDouble(const std::string& text, int& consumed)
        {
            if (text.empty())
            {
                return false;
            }
            errno = 0;
            char* end = nullptr;
            (void)std::strtod(text.c_str(), &end);
            if (end == text.c_str() || errno == ERANGE)
            {
                return false;
            }
            consumed = static_cast<int>(end - text.c_str());
            return consumed == static_cast<int>(text.size());
        }

        bool ParseStringLiteral(const std::string& text, std::string& value)
        {
            if (text.size() < 2 || text.front() != '\'' || text.back() != '\'')
            {
                return false;
            }
            value.clear();
            for (std::size_t i = 1; i + 1 < text.size(); ++i)
            {
                if (text[i] == '\'')
                {
                    if (i + 1 >= text.size() - 1 || text[i + 1] != '\'')
                    {
                        return false;
                    }
                    value.push_back('\'');
                    ++i;
                }
                else
                {
                    value.push_back(text[i]);
                }
            }
            return true;
        }

        bool ParseNumericLiteral(const std::string& text, QueryDefaultValue& value)
        {
            int consumed = 0;
            if (ParseSignedInteger(text, consumed))
            {
                value.hasDefault = true;
                value.value = static_cast<std::int64_t>(std::strtoll(text.c_str(), nullptr, 10));
                return true;
            }
            if (ParseUnsignedInteger(text, consumed))
            {
                value.hasDefault = true;
                value.value = static_cast<std::uint64_t>(std::strtoull(text.c_str(), nullptr, 10));
                return true;
            }
            if (ParseDouble(text, consumed))
            {
                value.hasDefault = true;
                value.value = std::strtod(text.c_str(), nullptr);
                return true;
            }
            return false;
        }

        void ParseDefault(const std::string& raw, Detail::SnapshotColumn& column)
        {
            const std::string text = Trim(raw);
            if (text.empty())
            {
                return;
            }
            const std::string upper = Upper(text);
            if (upper == "NULL")
            {
                column.hasDefault = true;
                column.defaultIsExpression = false;
                column.defaultValue.value = nullptr;
                return;
            }
            if (upper == "TRUE" || upper == "FALSE")
            {
                column.hasDefault = true;
                column.defaultIsExpression = false;
                column.defaultValue.value = upper == "TRUE";
                return;
            }
            std::string stringValue;
            if (ParseStringLiteral(text, stringValue))
            {
                column.hasDefault = true;
                column.defaultIsExpression = false;
                column.defaultValue.value = std::move(stringValue);
                return;
            }
            if (ParseNumericLiteral(text, column.defaultValue))
            {
                column.hasDefault = true;
                column.defaultIsExpression = false;
                return;
            }
            column.hasDefault = true;
            column.defaultIsExpression = true;
            column.defaultExpression = text;
        }

        DbType DeclaredType(const std::string& declared)
        {
            std::string base;
            for (const char ch : declared)
            {
                if (ch == '(')
                {
                    break;
                }
                if (!std::isspace(static_cast<unsigned char>(ch)))
                {
                    base.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
                }
            }
            if (base.empty())
            {
                return DbType::Unknown;
            }
            const auto contains = [&base](const char* token) { return base.find(token) != std::string::npos; };
            if (contains("BOOL"))
            {
                return DbType::Boolean;
            }
            if (contains("BIGINT") || contains("INT8"))
            {
                return DbType::Int64;
            }
            if (contains("SMALLINT") || contains("INT2"))
            {
                return DbType::Int16;
            }
            if (contains("TINYINT"))
            {
                return DbType::Int8;
            }
            if (contains("JSON"))
            {
                return DbType::Json;
            }
            if (contains("UUID") || contains("GUID"))
            {
                return DbType::Uuid;
            }
            if (contains("DATETIME") || contains("TIMESTAMP"))
            {
                return DbType::DateTime;
            }
            if (contains("DATE"))
            {
                return DbType::Date;
            }
            if (contains("TIME"))
            {
                return DbType::Time;
            }
            if (contains("INTERVAL") || contains("POINT"))
            {
                return DbType::Other;
            }
            if (contains("INT"))
            {
                // SQLite 的 INTEGER 实际可保存 64 位有符号整数，快照跨引擎时按 Int64 映射以免溢出。
                return DbType::Int64;
            }
            if (contains("CHAR") || contains("CLOB") || contains("TEXT"))
            {
                return DbType::String;
            }
            if (contains("BLOB") || contains("BINARY"))
            {
                return DbType::Binary;
            }
            if (contains("FLOAT"))
            {
                return DbType::Float;
            }
            if (contains("REAL") || contains("DOUB"))
            {
                return DbType::Double;
            }
            if (contains("DECIMAL") || contains("NUMERIC") || contains("DEC") || contains("MONEY"))
            {
                return DbType::Decimal;
            }
            if (contains("BIT"))
            {
                return DbType::Bit;
            }
            return DbType::Other;
        }

        void ParseTypeSize(const std::string& declared, Detail::SnapshotColumn& column)
        {
            const std::size_t open = declared.find('(');
            const std::size_t close = declared.rfind(')');
            if (open == std::string::npos || close == std::string::npos || close <= open)
            {
                return;
            }
            std::vector<std::size_t> numbers;
            std::size_t position = open + 1;
            while (position < close)
            {
                while (position < close && (declared[position] == ' ' || declared[position] == ','))
                {
                    ++position;
                }
                std::size_t end = position;
                while (end < close && std::isdigit(static_cast<unsigned char>(declared[end])))
                {
                    ++end;
                }
                if (end == position)
                {
                    break;
                }
                try
                {
                    numbers.push_back(static_cast<std::size_t>(std::stoull(declared.substr(position, end - position))));
                }
                catch (...)
                {
                    break;
                }
                position = end;
            }
            if (numbers.empty())
            {
                return;
            }
            if (column.type == DbType::Decimal)
            {
                column.precision = numbers[0];
                if (numbers.size() > 1)
                {
                    column.scale = static_cast<unsigned int>(std::min<std::size_t>(
                        numbers[1], static_cast<std::size_t>(std::numeric_limits<unsigned int>::max())));
                }
            }
            else
            {
                column.length = numbers[0];
            }
        }

        bool IsEnabledFlag(const QueryRow& row, std::size_t index)
        {
            return index < row.size() && row[index].has_value() && *row[index] == "1";
        }

        bool ParseIntegerValue(const QueryRow& row, std::size_t index, long long& value)
        {
            if (index >= row.size() || !row[index].has_value() || row[index]->empty())
            {
                return false;
            }
            try
            {
                std::size_t consumed = 0;
                value = std::stoll(*row[index], &consumed);
                return consumed == row[index]->size();
            }
            catch (...)
            {
                return false;
            }
        }

        std::string QuoteIdentifierText(const std::string& identifier)
        {
            std::string quoted = "\"";
            for (const char value : identifier)
            {
                if (value == '"')
                {
                    quoted += "\"\"";
                }
                else
                {
                    quoted.push_back(value);
                }
            }
            quoted += "\"";
            return quoted;
        }

        bool Execute(Sql::Connection& connection, const std::string& sql, std::string& error)
        {
            const QueryResult result = connection.Query(sql);
            if (!result.ok)
            {
                error = result.error.empty() ? std::string("SQLite 执行失败") : result.error;
                return false;
            }
            return true;
        }

        std::string HexEncode(const std::string& text)
        {
            static const char* digits = "0123456789abcdef";
            std::string output;
            output.reserve(text.size() * 2);
            for (const unsigned char value : text)
            {
                output.push_back(digits[value >> 4]);
                output.push_back(digits[value & 0x0f]);
            }
            return output;
        }

        bool IsHex(const std::string& text)
        {
            if ((text.size() % 2) != 0)
            {
                return false;
            }
            for (const unsigned char value : text)
            {
                if (!std::isxdigit(value))
                {
                    return false;
                }
            }
            return true;
        }

        std::string QuoteSqlString(const std::string& value)
        {
            std::string output = "'";
            for (const char ch : value)
            {
                if (ch == '\'')
                {
                    output += "''";
                }
                else
                {
                    output.push_back(ch);
                }
            }
            output += "'";
            return output;
        }

        std::string DefaultLiteral(const QueryDefaultValue& value)
        {
            if (std::holds_alternative<std::nullptr_t>(value.value))
            {
                return "NULL";
            }
            if (const bool* boolean = std::get_if<bool>(&value.value))
            {
                return *boolean ? "1" : "0";
            }
            if (const std::int64_t* integer = std::get_if<std::int64_t>(&value.value))
            {
                return std::to_string(*integer);
            }
            if (const std::uint64_t* integer = std::get_if<std::uint64_t>(&value.value))
            {
                return std::to_string(*integer);
            }
            if (const double* number = std::get_if<double>(&value.value))
            {
                std::ostringstream stream;
                stream << std::setprecision(17) << *number;
                return stream.str();
            }
            if (const std::string* text = std::get_if<std::string>(&value.value))
            {
                return QuoteSqlString(*text);
            }
            return "NULL";
        }

        std::string ExpressionKey(const std::string& expression)
        {
            std::string normalized = Upper(expression);
            std::size_t begin = 0;
            std::size_t end = normalized.size();
            while (begin < end && std::isspace(static_cast<unsigned char>(normalized[begin])))
            {
                ++begin;
            }
            while (end > begin && std::isspace(static_cast<unsigned char>(normalized[end - 1])))
            {
                --end;
            }
            normalized = normalized.substr(begin, end - begin);
            while (normalized.size() >= 2 && normalized.front() == '(' && normalized.back() == ')')
            {
                normalized = Trim(normalized.substr(1, normalized.size() - 2));
            }
            return normalized;
        }

        bool MapDefaultExpression(const std::string& expression, std::string& mapped)
        {
            const std::string key = ExpressionKey(expression);
            if (key == "CURRENT_TIMESTAMP" || key == "CURRENT_TIMESTAMP()" || key == "NOW()" ||
                key == "GETDATE()" || key == "GETUTCDATE()" || key == "SYSDATETIME()" ||
                key == "SYSDATETIMEOFFSET()" || key == "LOCALTIMESTAMP" || key == "LOCALTIMESTAMP()")
            {
                mapped = "CURRENT_TIMESTAMP";
                return true;
            }
            if (key == "CURRENT_DATE" || key == "CURRENT_DATE()" || key == "CURDATE()")
            {
                mapped = "CURRENT_DATE";
                return true;
            }
            if (key == "CURRENT_TIME" || key == "CURRENT_TIME()" || key == "CURTIME()")
            {
                mapped = "CURRENT_TIME";
                return true;
            }
            if (key == "UUID()" || key == "NEWID()" || key == "GEN_RANDOM_UUID()" ||
                key == "UUID_GENERATE_V4()")
            {
                mapped = "lower(hex(randomblob(16)))";
                return true;
            }
            return false;
        }

        std::string TargetColumnType(const Detail::SnapshotColumn& column, bool sameEngine,
                                     std::vector<std::string>& warnings, bool& integerType)
        {
            integerType = false;
            if (sameEngine && !column.nativeType.empty())
            {
                integerType = Upper(column.nativeType).find("INT") != std::string::npos;
                return column.nativeType;
            }
            if (column.unsignedType && column.type == DbType::Int64)
            {
                warnings.push_back("列 " + column.name + " 的 64 位无符号整数映射为 SQLite TEXT 以保留完整取值范围");
                return "TEXT";
            }
            switch (column.type)
            {
            case DbType::Boolean:
            case DbType::Int8:
            case DbType::Int16:
            case DbType::Int32:
            case DbType::Int64:
                integerType = true;
                return "INTEGER";
            case DbType::Bit:
                return "TEXT";
            case DbType::Float:
            case DbType::Double:
                return "REAL";
            case DbType::Decimal:
                return "NUMERIC";
            case DbType::Binary:
                return "BLOB";
            case DbType::String:
            case DbType::Date:
            case DbType::Time:
            case DbType::DateTime:
            case DbType::Json:
            case DbType::Uuid:
                return "TEXT";
            case DbType::Null:
            case DbType::Unknown:
            case DbType::Other:
                if (!column.nativeType.empty())
                {
                    warnings.push_back("列 " + column.name + " 的原生类型 " + column.nativeType +
                                       " 无法映射，目标使用 TEXT");
                }
                return "TEXT";
            }
            return "TEXT";
        }

        std::string NormalizePathForCompare(const fs::path& path)
        {
            std::error_code error;
            fs::path absolute = fs::absolute(path, error);
            if (error)
            {
                absolute = path;
            }
            std::string text = absolute.lexically_normal().generic_string();
#ifdef _WIN32
            for (char& ch : text)
            {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
#endif
            while (text.size() > 1 && text.back() == '/')
            {
                text.pop_back();
            }
            return text;
        }

        bool PathWithin(const std::string& parent, const std::string& child)
        {
            if (parent.empty() || child.empty())
            {
                return false;
            }
            if (child == parent)
            {
                return true;
            }
            std::string prefix = parent;
            if (prefix.back() != '/')
            {
                prefix.push_back('/');
            }
            return child.compare(0, prefix.size(), prefix) == 0;
        }

        bool IsPlainSnapshotName(const std::string& name)
        {
            if (name.empty() || name == "." || name == "..")
            {
                return false;
            }
            for (const char ch : name)
            {
                if (ch == '/' || ch == '\\' || ch == ':' || ch == '\0')
                {
                    return false;
                }
            }
            return true;
        }

        class SQLiteSnapshotDriver final : public Detail::DbPoolSnapshotDriver
        {
        public:
            std::string Name() const override
            {
                return "sqlite";
            }

            bool ValidateConfig(const std::any& connectionConfig, std::string& error) const override
            {
                const Config* config = std::any_cast<Config>(&connectionConfig);
                if (config == nullptr)
                {
                    error = "当前配置不是 SQLite::Config";
                    return false;
                }
                if (config->path.empty() || config->path == ":memory:" ||
                    (config->openFlags & SQLITE_OPEN_MEMORY) != 0)
                {
                    error = "SQLite 内存数据库不支持数据库快照，请提供文件路径（目标为目录）";
                    return false;
                }
                if (config->path.rfind("file:", 0) == 0)
                {
                    error = "SQLite URI 路径不支持数据库快照，请使用普通文件/目录路径";
                    return false;
                }
                return true;
            }

            std::shared_ptr<Sql::Connection> Connect(const std::any& connectionConfig,
                                                     std::string& error) const override
            {
                const Config* config = std::any_cast<Config>(&connectionConfig);
                if (config == nullptr)
                {
                    error = "当前配置不是 SQLite::Config";
                    return nullptr;
                }
                std::shared_ptr<Connection> connection = std::make_shared<Connection>(false);
                if (!connection->Connect(*config))
                {
                    error = "SQLite 连接失败：" + config->path;
                    return nullptr;
                }
                return connection;
            }

            bool IsSameSourceAndTarget(const std::any& sourceConfig,
                                       const std::any& targetConfig) const override
            {
                const Config* source = std::any_cast<Config>(&sourceConfig);
                const Config* target = std::any_cast<Config>(&targetConfig);
                if (source == nullptr || target == nullptr)
                {
                    return false;
                }
                const fs::path sourceFile = fs::u8path(source->path);
                const std::string sourceDirectory = NormalizePathForCompare(sourceFile.parent_path());
                const std::string targetDirectory = NormalizePathForCompare(fs::u8path(target->path));
                return PathWithin(sourceDirectory, targetDirectory) || PathWithin(targetDirectory, sourceDirectory);
            }

            bool BeginSnapshot(Sql::Connection& connection, std::string& error) const override
            {
                return Execute(connection, "BEGIN TRANSACTION;", error);
            }

            bool EndSnapshot(Sql::Connection& connection, bool commit, std::string& error) const override
            {
                return Execute(connection, commit ? "COMMIT;" : "ROLLBACK;", error);
            }

            bool ExtractTables(Sql::Connection& connection, std::vector<Detail::SnapshotTable>& tables,
                               std::vector<std::string>& warnings, std::string& error) const override
            {
                tables.clear();
                const QueryResult listed = connection.Query(
                    "SELECT name, sql FROM sqlite_master WHERE type = 'table' "
                    "AND name NOT LIKE 'sqlite_%' ORDER BY name;");
                if (!listed.ok)
                {
                    error = listed.error;
                    return false;
                }

                for (const QueryRow& tableRow : listed.data.rows)
                {
                    if (tableRow.size() < 2 || !tableRow[0].has_value() || tableRow[0]->empty())
                    {
                        continue;
                    }
                    Detail::SnapshotTable table;
                    table.name = *tableRow[0];
                    const std::string createSql = tableRow[1].has_value() ? *tableRow[1] : std::string();
                    if (Upper(createSql).find("CREATE VIRTUAL TABLE") != std::string::npos)
                    {
                        warnings.push_back("SQLite 虚拟表 " + table.name +
                                           " 将按普通表复制数据，不会保留虚拟表扩展语义");
                    }

                    const QueryResult columns = connection.Query("PRAGMA table_info(" +
                                                                 QuoteIdentifierText(table.name) + ");");
                    if (!columns.ok)
                    {
                        error = "读取 SQLite 表 " + table.name + " 的列失败：" + columns.error;
                        return false;
                    }
                    std::vector<std::pair<long long, std::string>> primaryKeyOrder;
                    for (const QueryRow& row : columns.data.rows)
                    {
                        if (row.size() < 6 || !row[1].has_value())
                        {
                            continue;
                        }
                        Detail::SnapshotColumn column;
                        column.name = *row[1];
                        column.nativeType = row[2].has_value() ? Trim(*row[2]) : std::string();
                        column.type = DeclaredType(column.nativeType);
                        if (row[3].has_value())
                        {
                            column.nullable = *row[3] == "0";
                        }
                        if (row[5].has_value() && !row[5]->empty())
                        {
                            long long pkOrder = 0;
                            if (ParseIntegerValue(row, 5, pkOrder) && pkOrder > 0)
                            {
                                column.primaryKey = true;
                                primaryKeyOrder.emplace_back(pkOrder, column.name);
                            }
                        }
                        ParseTypeSize(column.nativeType, column);
                        if (row[4].has_value())
                        {
                            ParseDefault(*row[4], column);
                        }
                        table.columns.push_back(std::move(column));
                    }

                    std::sort(primaryKeyOrder.begin(), primaryKeyOrder.end(),
                              [](const std::pair<long long, std::string>& left,
                                 const std::pair<long long, std::string>& right)
                              { return left.first < right.first; });
                    for (const auto& entry : primaryKeyOrder)
                    {
                        table.primaryKey.push_back(entry.second);
                    }
                    if (table.primaryKey.size() == 1 &&
                        Upper(createSql).find("AUTOINCREMENT") != std::string::npos)
                    {
                        for (Detail::SnapshotColumn& column : table.columns)
                        {
                            if (column.name == table.primaryKey[0])
                            {
                                column.autoIncrement = true;
                            }
                        }
                    }

                    const QueryResult indexList =
                        connection.Query("PRAGMA index_list(" + QuoteIdentifierText(table.name) + ");");
                    if (!indexList.ok)
                    {
                        error = "读取 SQLite 表 " + table.name + " 的索引失败：" + indexList.error;
                        return false;
                    }
                    for (const QueryRow& indexRow : indexList.data.rows)
                    {
                        if (indexRow.size() < 5 || !indexRow[1].has_value())
                        {
                            continue;
                        }
                        const std::string indexName = *indexRow[1];
                        const std::string origin = indexRow[3].has_value() ? *indexRow[3] : std::string();
                        if (origin == "pk")
                        {
                            continue;
                        }
                        if (IsEnabledFlag(indexRow, 4))
                        {
                            warnings.push_back("SQLite 表 " + table.name + " 的部分索引 " + indexName +
                                               " 无法映射（未保留 WHERE 条件），已跳过");
                            continue;
                        }

                        const QueryResult indexInfo =
                            connection.Query("PRAGMA index_info(" + QuoteIdentifierText(indexName) + ");");
                        if (!indexInfo.ok)
                        {
                            error = "读取 SQLite 索引 " + indexName + " 的列失败：" + indexInfo.error;
                            return false;
                        }
                        std::vector<std::pair<long long, std::string>> indexedColumns;
                        bool expressionIndex = false;
                        for (const QueryRow& infoRow : indexInfo.data.rows)
                        {
                            long long sequence = 0;
                            if (!ParseIntegerValue(infoRow, 0, sequence))
                            {
                                continue;
                            }
                            if (infoRow.size() < 3 || !infoRow[2].has_value() || infoRow[2]->empty())
                            {
                                expressionIndex = true;
                                break;
                            }
                            indexedColumns.emplace_back(sequence, *infoRow[2]);
                        }
                        if (expressionIndex)
                        {
                            warnings.push_back("SQLite 表 " + table.name + " 的表达式索引 " + indexName +
                                               " 无法映射，已跳过");
                            continue;
                        }
                        std::sort(indexedColumns.begin(), indexedColumns.end(),
                                  [](const std::pair<long long, std::string>& left,
                                     const std::pair<long long, std::string>& right)
                                  { return left.first < right.first; });
                        std::vector<std::string> columnsForIndex;
                        for (const auto& entry : indexedColumns)
                        {
                            columnsForIndex.push_back(entry.second);
                        }
                        if (columnsForIndex.empty())
                        {
                            continue;
                        }
                        if (origin == "u")
                        {
                            Detail::SnapshotUniqueKey key;
                            key.name = indexName;
                            key.columns = std::move(columnsForIndex);
                            table.uniqueKeys.push_back(std::move(key));
                        }
                        else
                        {
                            Detail::SnapshotIndex index;
                            index.name = indexName;
                            index.columns = std::move(columnsForIndex);
                            index.unique = IsEnabledFlag(indexRow, 2);
                            table.indexes.push_back(std::move(index));
                        }
                    }
                    tables.push_back(std::move(table));
                }
                return true;
            }

            bool ExtractObjects(Sql::Connection& connection, std::vector<Detail::SnapshotObject>& objects,
                                std::string& error) const override
            {
                objects.clear();
                const QueryResult result = connection.Query(
                    "SELECT type, name, sql FROM sqlite_master WHERE type IN ('view', 'trigger') "
                    "AND name NOT LIKE 'sqlite_%' "
                    "ORDER BY CASE type WHEN 'view' THEN 0 ELSE 1 END, name;");
                if (!result.ok)
                {
                    error = result.error;
                    return false;
                }
                for (const QueryRow& row : result.data.rows)
                {
                    if (row.size() < 3 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value())
                    {
                        continue;
                    }
                    Detail::SnapshotObject object;
                    object.kind = *row[0] == "view" ? Detail::SnapshotObjectKind::View
                                                    : Detail::SnapshotObjectKind::Trigger;
                    object.name = *row[1];
                    object.definition = *row[2];
                    objects.push_back(std::move(object));
                }
                return true;
            }

            std::string BuildDataSelectSql(const Detail::SnapshotTable& table, const std::string&,
                                           const std::string& name) const override
            {
                std::string sql = "SELECT ";
                for (std::size_t i = 0; i < table.columns.size(); ++i)
                {
                    if (i > 0)
                    {
                        sql += ", ";
                    }
                    const Detail::SnapshotColumn& column = table.columns[i];
                    const std::string identifier = QuoteIdentifier(column.name);
                    if (column.type == DbType::Binary)
                    {
                        sql += "hex(" + identifier + ")";
                    }
                    else if (column.type == DbType::Boolean)
                    {
                        sql += "CASE WHEN " + identifier + " IS NULL THEN NULL WHEN CAST(" + identifier +
                               " AS INTEGER) <> 0 OR lower(CAST(" + identifier +
                               " AS TEXT)) IN ('t','true','yes','y','on') THEN '1' ELSE '0' END";
                    }
                    else
                    {
                        sql += identifier;
                    }
                }
                sql += " FROM " + QuoteIdentifier(name);
                return sql;
            }

            std::string QuoteIdentifier(const std::string& identifier) const override
            {
                return QuoteIdentifierText(identifier);
            }

            bool TargetSupportsSchemas() const override
            {
                return false;
            }

            std::string TargetDefaultSchema() const override
            {
                return {};
            }

            std::string BuildCreateSchemaSql(const std::string&) const override
            {
                return {};
            }

            std::size_t MaxIdentifierLength() const override
            {
                return 1024;
            }

            std::string BuildCreateTableSql(const Detail::SnapshotTable& table, const std::string&,
                                            const std::string& targetTable, bool sameEngine,
                                            std::vector<std::string>& warnings) const override
            {
                bool inlineAutoIncrement = false;
                std::string autoIncrementColumn;
                if (table.primaryKey.size() == 1)
                {
                    for (const Detail::SnapshotColumn& column : table.columns)
                    {
                        if (column.name == table.primaryKey[0] && column.autoIncrement)
                        {
                            bool integerType = false;
                            const std::string mapped = TargetColumnType(column, sameEngine, warnings, integerType);
                            if (integerType && Upper(mapped) == "INTEGER")
                            {
                                inlineAutoIncrement = true;
                                autoIncrementColumn = column.name;
                            }
                            else
                            {
                                warnings.push_back("列 " + column.name +
                                                   " 的自增属性无法映射为 SQLite AUTOINCREMENT，目标仅保留主键");
                            }
                        }
                    }
                }

                std::string sql = "CREATE TABLE " + QuoteIdentifier(targetTable) + " (";
                for (std::size_t i = 0; i < table.columns.size(); ++i)
                {
                    const Detail::SnapshotColumn& column = table.columns[i];
                    if (i > 0)
                    {
                        sql += ", ";
                    }
                    bool integerType = false;
                    std::string type = TargetColumnType(column, sameEngine, warnings, integerType);
                    const bool useInline = inlineAutoIncrement && column.name == autoIncrementColumn;
                    if (useInline)
                    {
                        type = "INTEGER";
                    }
                    sql += QuoteIdentifier(column.name);
                    sql += " ";
                    sql += type;
                    if (useInline)
                    {
                        sql += " PRIMARY KEY AUTOINCREMENT";
                    }
                    if (!column.nullable)
                    {
                        sql += " NOT NULL";
                    }
                    if (column.hasDefault && !column.autoIncrement)
                    {
                        if (!column.defaultIsExpression)
                        {
                            sql += " DEFAULT " + DefaultLiteral(column.defaultValue);
                        }
                        else if (sameEngine)
                        {
                            sql += " DEFAULT " + column.defaultExpression;
                        }
                        else
                        {
                            std::string mappedDefault;
                            if (MapDefaultExpression(column.defaultExpression, mappedDefault))
                            {
                                sql += " DEFAULT " + mappedDefault;
                            }
                            else
                            {
                                warnings.push_back("列 " + column.name + " 的默认值表达式 " +
                                                   column.defaultExpression +
                                                   " 无法跨引擎映射，目标列未设置默认值");
                            }
                        }
                    }
                }
                if (!table.primaryKey.empty() && !inlineAutoIncrement)
                {
                    sql += ", PRIMARY KEY (";
                    for (std::size_t i = 0; i < table.primaryKey.size(); ++i)
                    {
                        if (i > 0)
                        {
                            sql += ", ";
                        }
                        sql += QuoteIdentifier(table.primaryKey[i]);
                    }
                    sql += ")";
                }
                for (const Detail::SnapshotUniqueKey& key : table.uniqueKeys)
                {
                    sql += ", UNIQUE (";
                    for (std::size_t i = 0; i < key.columns.size(); ++i)
                    {
                        if (i > 0)
                        {
                            sql += ", ";
                        }
                        sql += QuoteIdentifier(key.columns[i]);
                    }
                    sql += ")";
                }
                sql += ");";
                return sql;
            }

            std::string BuildCreateIndexSql(const Detail::SnapshotTable&, const Detail::SnapshotIndex& index,
                                            const std::string&, const std::string& targetTable,
                                            std::size_t ordinal, bool,
                                            std::vector<std::string>&) const override
            {
                std::string sql = "CREATE ";
                if (index.unique)
                {
                    sql += "UNIQUE ";
                }
                sql += "INDEX " + QuoteIdentifier("dbpool_ix_" + std::to_string(ordinal)) + " ON " +
                       QuoteIdentifier(targetTable) + " (";
                for (std::size_t i = 0; i < index.columns.size(); ++i)
                {
                    if (i > 0)
                    {
                        sql += ", ";
                    }
                    sql += QuoteIdentifier(index.columns[i]);
                }
                sql += ");";
                return sql;
            }

            bool QuoteValueForSnapshot(const Detail::SnapshotColumn& column, const std::string* value,
                                       bool, std::string& output) const override
            {
                if (value == nullptr)
                {
                    output = "NULL";
                    return true;
                }
                if (column.type == DbType::Binary)
                {
                    if (!IsHex(*value))
                    {
                        return false;
                    }
                    output = "X'" + *value + "'";
                    return true;
                }
                if (column.type == DbType::Boolean)
                {
                    if (*value == "1" || *value == "true" || *value == "TRUE")
                    {
                        output = "1";
                        return true;
                    }
                    if (*value == "0" || *value == "false" || *value == "FALSE")
                    {
                        output = "0";
                        return true;
                    }
                    return false;
                }
                output = "CAST(X'" + HexEncode(*value) + "' AS TEXT)";
                return true;
            }

            bool BeginTableLoad(Sql::Connection&, const std::string&, const std::string&,
                                const Detail::SnapshotTable&, std::string&) const override
            {
                return true;
            }

            bool EndTableLoad(Sql::Connection&, const std::string&, const std::string&,
                              const Detail::SnapshotTable&, std::string&) const override
            {
                return true;
            }

            Detail::SnapshotCreateResult CreateSnapshot(const std::any& targetConfig, const std::string& name,
                                                         std::shared_ptr<Sql::Connection>& target,
                                                         std::string& output,
                                                         std::string& error) const override
            {
                const Config* config = std::any_cast<Config>(&targetConfig);
                if (config == nullptr)
                {
                    error = "目标连接配置不是 SQLite::Config";
                    return Detail::SnapshotCreateResult::Failed;
                }
                if (!IsPlainSnapshotName(name))
                {
                    error = "SQLite 快照文件名非法";
                    return Detail::SnapshotCreateResult::Failed;
                }
                try
                {
                    const fs::path directory = fs::u8path(config->path);
                    std::error_code pathError;
                    if (fs::exists(directory, pathError))
                    {
                        if (pathError || !fs::is_directory(directory, pathError))
                        {
                            error = "SQLite 目标路径必须是目录：" + config->path;
                            return Detail::SnapshotCreateResult::Failed;
                        }
                    }
                    else if (pathError || !fs::create_directories(directory, pathError))
                    {
                        error = "创建 SQLite 快照目录失败：" +
                                (pathError ? pathError.message() : std::string("无法创建目录"));
                        return Detail::SnapshotCreateResult::Failed;
                    }

                    const fs::path destination = directory / (name + ".sqlite");
                    if (fs::exists(destination, pathError))
                    {
                        if (pathError)
                        {
                            error = "检查 SQLite 快照文件失败：" + pathError.message();
                            return Detail::SnapshotCreateResult::Failed;
                        }
                        return Detail::SnapshotCreateResult::AlreadyExists;
                    }

                    Config targetConnectionConfig = *config;
                    targetConnectionConfig.path = destination.u8string();
                    targetConnectionConfig.openFlags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
                    std::shared_ptr<Connection> newTarget = std::make_shared<Connection>(false);
                    if (!newTarget->Connect(targetConnectionConfig))
                    {
                        std::error_code removeError;
                        fs::remove(destination, removeError);
                        error = "创建 SQLite 快照数据库失败：" + destination.u8string();
                        return Detail::SnapshotCreateResult::Failed;
                    }
                    target = std::move(newTarget);
                    output = destination.u8string();
                    return Detail::SnapshotCreateResult::Success;
                }
                catch (const std::exception& ex)
                {
                    error = std::string("创建 SQLite 快照失败：") + ex.what();
                    return Detail::SnapshotCreateResult::Failed;
                }
            }

            bool ListSnapshots(const std::any& targetConfig, std::vector<std::string>& names,
                               std::string& error) const override
            {
                names.clear();
                const Config* config = std::any_cast<Config>(&targetConfig);
                if (config == nullptr)
                {
                    error = "目标连接配置不是 SQLite::Config";
                    return false;
                }
                try
                {
                    const fs::path directory = fs::u8path(config->path);
                    std::error_code pathError;
                    if (!fs::exists(directory, pathError))
                    {
                        return true;
                    }
                    if (pathError || !fs::is_directory(directory, pathError))
                    {
                        error = "SQLite 目标路径不是目录：" + config->path;
                        return false;
                    }
                    for (fs::directory_iterator it(directory, pathError), end; !pathError && it != end;
                         it.increment(pathError))
                    {
                        std::error_code fileError;
                        if (!it->is_regular_file(fileError))
                        {
                            continue;
                        }
                        const std::string fileName = it->path().filename().u8string();
                        const std::string suffix = ".sqlite";
                        if (fileName.size() <= suffix.size() ||
                            fileName.compare(fileName.size() - suffix.size(), suffix.size(), suffix) != 0 ||
                            fileName.rfind("dbpool_bak_", 0) != 0)
                        {
                            continue;
                        }
                        names.push_back(fileName.substr(0, fileName.size() - suffix.size()));
                    }
                    if (pathError)
                    {
                        error = "扫描 SQLite 快照目录失败：" + pathError.message();
                        return false;
                    }
                    std::sort(names.begin(), names.end());
                    return true;
                }
                catch (const std::exception& ex)
                {
                    error = std::string("列出 SQLite 快照失败：") + ex.what();
                    return false;
                }
            }

            bool DropSnapshot(const std::any& targetConfig, const std::string& name,
                              std::string& error) const override
            {
                const Config* config = std::any_cast<Config>(&targetConfig);
                if (config == nullptr)
                {
                    error = "目标连接配置不是 SQLite::Config";
                    return false;
                }
                if (!IsPlainSnapshotName(name))
                {
                    error = "SQLite 快照名称非法";
                    return false;
                }
                try
                {
                    const fs::path destination = fs::u8path(config->path) / (name + ".sqlite");
                    std::error_code pathError;
                    if (!fs::exists(destination, pathError))
                    {
                        return true;
                    }
                    if (pathError)
                    {
                        error = "检查 SQLite 快照文件失败：" + pathError.message();
                        return false;
                    }
                    if (!fs::remove(destination, pathError))
                    {
                        error = "删除 SQLite 快照文件失败：" +
                                (pathError ? pathError.message() : std::string("未知错误"));
                        return false;
                    }
                    return true;
                }
                catch (const std::exception& ex)
                {
                    error = std::string("删除 SQLite 快照失败：") + ex.what();
                    return false;
                }
            }
        };
    } // namespace

    std::shared_ptr<Detail::DbPoolSnapshotDriver> CreateSnapshotDriver()
    {
        return std::make_shared<SQLiteSnapshotDriver>();
    }
} // namespace Sql::SQLite
