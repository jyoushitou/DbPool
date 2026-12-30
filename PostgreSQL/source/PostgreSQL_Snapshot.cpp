/// @file        PostgreSQL/source/PostgreSQL_Snapshot.cpp
/// @brief       PostgreSQL 数据库快照驱动：读取表/约束/索引/对象，并创建或删除独立快照数据库
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "PostgreSQL_Snapshot.h"

#include "PostgreSQL_Connection.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Sql::PostgreSQL
{
    namespace
    {
        namespace Detail = Sql::Detail;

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

        std::string Lower(std::string text)
        {
            for (char& value : text)
            {
                value = static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
            }
            return text;
        }

        std::string Upper(std::string text)
        {
            for (char& value : text)
            {
                value = static_cast<char>(std::toupper(static_cast<unsigned char>(value)));
            }
            return text;
        }

        bool Execute(Sql::Connection& connection, const std::string& sql, std::string& error)
        {
            const QueryResult result = connection.Query(sql);
            if (!result.ok)
            {
                error = result.error.empty() ? std::string("PostgreSQL 执行失败") : result.error;
                return false;
            }
            return true;
        }

        std::string QuoteIdentifierText(const std::string& identifier)
        {
            std::string quoted = "\"";
            for (const char ch : identifier)
            {
                if (ch == '"')
                {
                    quoted += "\"\"";
                }
                else
                {
                    quoted.push_back(ch);
                }
            }
            quoted += "\"";
            return quoted;
        }

        std::string QuoteString(const std::string& value)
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

        std::string QualifiedName(const std::string& schema, const std::string& table)
        {
            std::string sql;
            if (!schema.empty())
            {
                sql += QuoteIdentifierText(schema) + ".";
            }
            sql += QuoteIdentifierText(table);
            return sql;
        }

        bool IsSnapshotName(const std::string& name)
        {
            if (name.size() < 12 || name.compare(0, 11, "dbpool_bak_") != 0)
            {
                return false;
            }
            for (const char ch : name)
            {
                if (!(std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' || ch == '-'))
                {
                    return false;
                }
            }
            return true;
        }

        bool ParseSize(const QueryRow& row, std::size_t index, std::size_t& value)
        {
            if (index >= row.size() || !row[index].has_value() || row[index]->empty())
            {
                return false;
            }
            try
            {
                std::size_t consumed = 0;
                const unsigned long long parsed = std::stoull(*row[index], &consumed);
                if (consumed != row[index]->size())
                {
                    return false;
                }
                value = static_cast<std::size_t>(parsed);
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        bool ParseSigned(const std::string& text, int& consumed)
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

        bool ParseUnsigned(const std::string& text, int& consumed)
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

        bool ParseNumericDefault(const std::string& text, QueryDefaultValue& value)
        {
            int consumed = 0;
            if (ParseSigned(text, consumed))
            {
                value.hasDefault = true;
                value.value = static_cast<std::int64_t>(std::strtoll(text.c_str(), nullptr, 10));
                return true;
            }
            if (ParseUnsigned(text, consumed))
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

        DbType PostgreSqlDataType(const std::string& typeName)
        {
            const std::string type = Lower(typeName);
            if (!type.empty() && type[0] == '_')
            {
                return DbType::Other;
            }
            if (type == "bool")
            {
                return DbType::Boolean;
            }
            if (type == "int2")
            {
                return DbType::Int16;
            }
            if (type == "int4")
            {
                return DbType::Int32;
            }
            if (type == "int8")
            {
                return DbType::Int64;
            }
            if (type == "float4")
            {
                return DbType::Float;
            }
            if (type == "float8")
            {
                return DbType::Double;
            }
            if (type == "numeric" || type == "money")
            {
                return DbType::Decimal;
            }
            if (type == "bpchar" || type == "char" || type == "varchar" || type == "text" || type == "name")
            {
                return DbType::String;
            }
            if (type == "bytea")
            {
                return DbType::Binary;
            }
            if (type == "date")
            {
                return DbType::Date;
            }
            if (type == "time" || type == "timetz")
            {
                return DbType::Time;
            }
            if (type == "timestamp" || type == "timestamptz")
            {
                return DbType::DateTime;
            }
            if (type == "json" || type == "jsonb")
            {
                return DbType::Json;
            }
            if (type == "uuid")
            {
                return DbType::Uuid;
            }
            if (type == "bit" || type == "varbit")
            {
                return DbType::Bit;
            }
            return DbType::Other;
        }

        std::string StripOuterParens(std::string text)
        {
            text = Trim(text);
            while (text.size() >= 2 && text.front() == '(' && text.back() == ')')
            {
                int depth = 0;
                bool envelopes = true;
                for (std::size_t i = 0; i < text.size(); ++i)
                {
                    if (text[i] == '(')
                    {
                        ++depth;
                    }
                    else if (text[i] == ')')
                    {
                        --depth;
                        if (depth == 0 && i + 1 != text.size())
                        {
                            envelopes = false;
                            break;
                        }
                    }
                }
                if (!envelopes || depth != 0)
                {
                    break;
                }
                text = Trim(text.substr(1, text.size() - 2));
            }
            return text;
        }

        bool ParseQuotedString(const std::string& text, std::string& value, std::size_t& after)
        {
            if (text.empty() || text.front() != '\'')
            {
                return false;
            }
            value.clear();
            std::size_t i = 1;
            while (i < text.size())
            {
                if (text[i] == '\'')
                {
                    if (i + 1 < text.size() && text[i + 1] == '\'')
                    {
                        value.push_back('\'');
                        i += 2;
                        continue;
                    }
                    after = i + 1;
                    return true;
                }
                value.push_back(text[i]);
                ++i;
            }
            return false;
        }

        bool ParseDefault(const std::string& expression, QueryDefaultValue& value, bool& isExpression,
                          std::string& expressionOut)
        {
            const std::string text = Trim(expression);
            std::string stringValue;
            std::size_t afterQuote = 0;
            if (ParseQuotedString(text, stringValue, afterQuote))
            {
                const std::string rest = Trim(text.substr(afterQuote));
                if (rest.empty() || rest.rfind("::", 0) == 0)
                {
                    value.hasDefault = true;
                    value.value = std::move(stringValue);
                    isExpression = false;
                    return true;
                }
            }
            std::string head = StripOuterParens(text);
            const std::size_t castPosition = head.find("::");
            if (castPosition != std::string::npos)
            {
                head = Trim(head.substr(0, castPosition));
            }
            const std::string upper = Upper(head);
            if (upper == "NULL")
            {
                value.hasDefault = true;
                value.value = nullptr;
                isExpression = false;
                return true;
            }
            if (upper == "TRUE" || upper == "FALSE")
            {
                value.hasDefault = true;
                value.value = upper == "TRUE";
                isExpression = false;
                return true;
            }
            if (ParseNumericDefault(head, value))
            {
                isExpression = false;
                return true;
            }
            isExpression = true;
            expressionOut = text;
            return true;
        }

        void ParseTypeModifiers(const std::string& nativeType, Detail::SnapshotColumn& column)
        {
            const std::size_t open = nativeType.find('(');
            const std::size_t close = nativeType.rfind(')');
            if (open == std::string::npos || close == std::string::npos || close <= open)
            {
                return;
            }
            std::vector<std::size_t> numbers;
            std::size_t position = open + 1;
            while (position < close)
            {
                while (position < close && (nativeType[position] == ' ' || nativeType[position] == ','))
                {
                    ++position;
                }
                std::size_t end = position;
                while (end < close && std::isdigit(static_cast<unsigned char>(nativeType[end])))
                {
                    ++end;
                }
                if (end == position)
                {
                    break;
                }
                try
                {
                    numbers.push_back(static_cast<std::size_t>(std::stoull(nativeType.substr(position, end - position))));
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
            else if (column.type == DbType::String || column.type == DbType::Binary || column.type == DbType::Bit)
            {
                column.length = numbers[0];
            }
        }

        std::string DefaultLiteral(const QueryDefaultValue& value)
        {
            if (std::holds_alternative<std::nullptr_t>(value.value))
            {
                return "NULL";
            }
            if (const bool* boolean = std::get_if<bool>(&value.value))
            {
                return *boolean ? "TRUE" : "FALSE";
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
                return QuoteString(*text);
            }
            return "NULL";
        }

        bool BooleanDefaultLiteral(const QueryDefaultValue& value, std::string& output)
        {
            if (std::holds_alternative<std::nullptr_t>(value.value))
            {
                output = "NULL";
                return true;
            }
            if (const bool* boolean = std::get_if<bool>(&value.value))
            {
                output = *boolean ? "TRUE" : "FALSE";
                return true;
            }
            if (const std::int64_t* integer = std::get_if<std::int64_t>(&value.value))
            {
                output = *integer != 0 ? "TRUE" : "FALSE";
                return true;
            }
            if (const std::uint64_t* integer = std::get_if<std::uint64_t>(&value.value))
            {
                output = *integer != 0 ? "TRUE" : "FALSE";
                return true;
            }
            if (const double* number = std::get_if<double>(&value.value))
            {
                output = *number != 0.0 ? "TRUE" : "FALSE";
                return true;
            }
            if (const std::string* text = std::get_if<std::string>(&value.value))
            {
                const std::string normalized = Lower(Trim(*text));
                if (normalized == "1" || normalized == "t" || normalized == "true" || normalized == "yes" ||
                    normalized == "y" || normalized == "on")
                {
                    output = "TRUE";
                    return true;
                }
                if (normalized == "0" || normalized == "f" || normalized == "false" || normalized == "no" ||
                    normalized == "n" || normalized == "off")
                {
                    output = "FALSE";
                    return true;
                }
            }
            return false;
        }

        std::string ExpressionKey(const std::string& expression)
        {
            std::string normalized = Upper(Trim(expression));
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
                key == "LOCALTIMESTAMP" || key == "LOCALTIMESTAMP()")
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
                mapped = "gen_random_uuid()";
                return true;
            }
            return false;
        }

        struct MappedType
        {
            std::string sql;
        };

        bool IsIdentityType(const std::string& type)
        {
            const std::string normalized = Lower(Trim(type));
            return normalized == "smallint" || normalized == "integer" || normalized == "bigint" ||
                   normalized == "int2" || normalized == "int4" || normalized == "int8";
        }

        MappedType MapType(const Detail::SnapshotColumn& column, bool sameEngine,
                           std::vector<std::string>& warnings)
        {
            if (sameEngine && column.builtInType && !column.nativeType.empty())
            {
                return MappedType{column.nativeType};
            }
            switch (column.type)
            {
            case DbType::Boolean:
                return MappedType{"BOOLEAN"};
            case DbType::Int8:
                return MappedType{"SMALLINT"};
            case DbType::Int16:
                return MappedType{column.unsignedType ? "INTEGER" : "SMALLINT"};
            case DbType::Int32:
                return MappedType{column.unsignedType ? "BIGINT" : "INTEGER"};
            case DbType::Int64:
                return MappedType{column.unsignedType ? "NUMERIC(20,0)" : "BIGINT"};
            case DbType::Float:
                return MappedType{"REAL"};
            case DbType::Double:
                return MappedType{"DOUBLE PRECISION"};
            case DbType::Decimal:
            {
                if (column.precision > 0)
                {
                    return MappedType{"NUMERIC(" + std::to_string(column.precision) + "," +
                                      std::to_string(column.scale) + ")"};
                }
                return MappedType{"NUMERIC"};
            }
            case DbType::String:
            {
                if (column.length == 0)
                {
                    return MappedType{"TEXT"};
                }
                if (column.length > 10485760)
                {
                    warnings.push_back("列 " + column.name + " 的字符串长度超过 PostgreSQL VARCHAR 上限，目标使用 TEXT");
                    return MappedType{"TEXT"};
                }
                return MappedType{"VARCHAR(" + std::to_string(column.length) + ")"};
            }
            case DbType::Binary:
                return MappedType{"BYTEA"};
            case DbType::Date:
                return MappedType{"DATE"};
            case DbType::Time:
                return MappedType{"TIME"};
            case DbType::DateTime:
                return MappedType{"TIMESTAMP"};
            case DbType::Json:
                return MappedType{"JSONB"};
            case DbType::Uuid:
                return MappedType{"UUID"};
            case DbType::Bit:
                warnings.push_back("列 " + column.name + " 的 BIT 类型按位串文本复制");
                return MappedType{"TEXT"};
            case DbType::Null:
            case DbType::Unknown:
            case DbType::Other:
                if (!column.nativeType.empty())
                {
                    warnings.push_back("列 " + column.name + " 的原生类型 " + column.nativeType +
                                       " 无法跨引擎映射，目标使用 TEXT");
                }
                return MappedType{"TEXT"};
            }
            return MappedType{"TEXT"};
        }

        std::string StringHash8(const std::string& text)
        {
            std::uint32_t hash = 2166136261u;
            for (const unsigned char value : text)
            {
                hash ^= value;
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

        struct IndexBuild
        {
            bool unique = false;
            bool valid = true;
            bool partial = false;
            bool expression = false;
            bool included = false;
            std::string method;
            std::vector<std::string> columns;
        };

        struct SequenceInfo
        {
            std::string name;
        };

        const char* const kUserSchemaFilter =
            "n.nspname NOT IN ('pg_catalog', 'information_schema') "
            "AND n.nspname NOT LIKE 'pg_toast%' AND n.nspname NOT LIKE 'pg_temp_%'";

        class PostgreSQLSnapshotDriver final : public Detail::DbPoolSnapshotDriver
        {
        public:
            std::string Name() const override
            {
                return "postgresql";
            }

            bool ValidateConfig(const std::any& connectionConfig, std::string& error) const override
            {
                if (std::any_cast<Config>(&connectionConfig) == nullptr)
                {
                    error = "当前配置不是 PostgreSQL::Config";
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
                    error = "当前配置不是 PostgreSQL::Config";
                    return nullptr;
                }
                if (config->database.empty())
                {
                    error = "PostgreSQL 快照源数据库名为空";
                    return nullptr;
                }
                std::shared_ptr<Connection> connection = std::make_shared<Connection>(false);
                if (!connection->Connect(*config))
                {
                    error = "连接 PostgreSQL 失败：" + config->host + ":" + std::to_string(config->port);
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
                auto normalizeHost = [](std::string host)
                {
                    host = Lower(Trim(host));
                    if (host == "localhost")
                    {
                        host = "127.0.0.1";
                    }
                    return host;
                };
                const unsigned short sourcePort = source->port == 0 ? 5432 : source->port;
                const unsigned short targetPort = target->port == 0 ? 5432 : target->port;
                return normalizeHost(source->host) == normalizeHost(target->host) && sourcePort == targetPort;
            }

            bool BeginSnapshot(Sql::Connection& connection, std::string& error) const override
            {
                return Execute(connection, "BEGIN TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY;", error);
            }

            bool EndSnapshot(Sql::Connection& connection, bool commit, std::string& error) const override
            {
                return Execute(connection, commit ? "COMMIT;" : "ROLLBACK;", error);
            }

            bool ExtractTables(Sql::Connection& connection, std::vector<Detail::SnapshotTable>& tables,
                               std::vector<std::string>& warnings, std::string& error) const override
            {
                tables.clear();
                const QueryResult tableResult = connection.Query(
                    "SELECT n.nspname, c.relname, c.relkind FROM pg_class c "
                    "JOIN pg_namespace n ON n.oid = c.relnamespace "
                    "WHERE c.relkind IN ('r', 'p', 'm') AND " + std::string(kUserSchemaFilter) +
                    " AND NOT EXISTS (SELECT 1 FROM pg_inherits i WHERE i.inhrelid = c.oid) "
                    "ORDER BY n.nspname, c.relname;");
                if (!tableResult.ok)
                {
                    error = tableResult.error;
                    return false;
                }
                std::map<std::pair<std::string, std::string>, std::size_t> tableIndex;
                for (const QueryRow& row : tableResult.data.rows)
                {
                    if (row.size() < 2 || !row[0].has_value() || !row[1].has_value())
                    {
                        continue;
                    }
                    Detail::SnapshotTable table;
                    table.schema = *row[0];
                    table.name = *row[1];
                    if (row.size() > 2 && row[2].has_value() && *row[2] == "m")
                    {
                        warnings.push_back("PostgreSQL 物化视图 " + table.schema + "." + table.name +
                                           " 将作为普通表复制数据，不会保留物化视图语义");
                    }
                    tableIndex[{table.schema, table.name}] = tables.size();
                    tables.push_back(std::move(table));
                }

                const QueryResult columnResult = connection.Query(
                    "SELECT n.nspname, c.relname, a.attname, t.typname, "
                    "format_type(a.atttypid, a.atttypmod), a.attnotnull, a.attidentity, a.attgenerated, "
                    "pg_get_expr(d.adbin, d.adrelid), "
                    "CASE WHEN t.typnamespace = 'pg_catalog'::regnamespace AND t.typtype = 'b' THEN 1 ELSE 0 END "
                    "FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                    "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped "
                    "JOIN pg_type t ON t.oid = a.atttypid "
                    "LEFT JOIN pg_attrdef d ON d.adrelid = c.oid AND d.adnum = a.attnum "
                    "WHERE c.relkind IN ('r', 'p', 'm') AND " + std::string(kUserSchemaFilter) +
                    " AND NOT EXISTS (SELECT 1 FROM pg_inherits i WHERE i.inhrelid = c.oid) "
                    "ORDER BY n.nspname, c.relname, a.attnum;");
                if (!columnResult.ok)
                {
                    error = columnResult.error;
                    return false;
                }
                for (const QueryRow& row : columnResult.data.rows)
                {
                    if (row.size() < 9 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value())
                    {
                        continue;
                    }
                    const auto found = tableIndex.find({*row[0], *row[1]});
                    if (found == tableIndex.end())
                    {
                        continue;
                    }
                    Detail::SnapshotTable& table = tables[found->second];
                    Detail::SnapshotColumn column;
                    column.name = *row[2];
                    const std::string typeName = row[3].has_value() ? Lower(*row[3]) : std::string();
                    column.nativeType = row[4].has_value() ? *row[4] : std::string();
                    column.builtInType = row.size() > 9 && row[9].has_value() && *row[9] == "1";
                    column.type = PostgreSqlDataType(typeName);
                    column.nullable = !(row[5].has_value() && *row[5] == "t");
                    const std::string identity = row[6].has_value() ? *row[6] : std::string();
                    const std::string generated = row[7].has_value() ? *row[7] : std::string();
                    const std::string defaultExpression = row[8].has_value() ? *row[8] : std::string();
                    const std::string lowerDefault = Lower(defaultExpression);
                    column.autoIncrement = !identity.empty() ||
                                           lowerDefault.rfind("nextval(", 0) == 0;
                    if (!generated.empty())
                    {
                        warnings.push_back("PostgreSQL 表 " + table.schema + "." + table.name + " 的生成列 " +
                                           column.name + " 将按普通列复制，不会保留生成表达式");
                    }
                    ParseTypeModifiers(column.nativeType, column);
                    if (!column.autoIncrement && !defaultExpression.empty())
                    {
                        bool isExpression = false;
                        std::string expressionOut;
                        if (ParseDefault(defaultExpression, column.defaultValue, isExpression, expressionOut))
                        {
                            column.hasDefault = true;
                            column.defaultIsExpression = isExpression;
                            if (isExpression)
                            {
                                column.defaultExpression = expressionOut;
                            }
                        }
                    }
                    if (!column.builtInType && !column.nativeType.empty())
                    {
                        warnings.push_back("PostgreSQL 表 " + table.schema + "." + table.name + " 的列 " + column.name +
                                           " 使用用户定义类型 " + column.nativeType +
                                           "，目标按通用类型复制");
                    }
                    table.columns.push_back(std::move(column));
                }

                const QueryResult primaryResult = connection.Query(
                    "SELECT n.nspname, c.relname, a.attname, k.ord FROM pg_constraint con "
                    "JOIN pg_class c ON c.oid = con.conrelid "
                    "JOIN pg_namespace n ON n.oid = c.relnamespace "
                    "JOIN LATERAL unnest(con.conkey) WITH ORDINALITY AS k(attnum, ord) ON true "
                    "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = k.attnum "
                    "WHERE con.contype = 'p' AND " + std::string(kUserSchemaFilter) +
                    " ORDER BY n.nspname, c.relname, k.ord;");
                if (!primaryResult.ok)
                {
                    error = primaryResult.error;
                    return false;
                }
                for (const QueryRow& row : primaryResult.data.rows)
                {
                    if (row.size() < 3 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value())
                    {
                        continue;
                    }
                    const auto found = tableIndex.find({*row[0], *row[1]});
                    if (found == tableIndex.end())
                    {
                        continue;
                    }
                    Detail::SnapshotTable& table = tables[found->second];
                    table.primaryKey.push_back(*row[2]);
                    for (Detail::SnapshotColumn& column : table.columns)
                    {
                        if (column.name == *row[2])
                        {
                            column.primaryKey = true;
                        }
                    }
                }

                std::map<std::pair<std::string, std::string>, std::map<std::string, std::vector<std::string>>>
                    uniqueColumns;
                const QueryResult uniqueResult = connection.Query(
                    "SELECT n.nspname, c.relname, con.conname, a.attname, k.ord FROM pg_constraint con "
                    "JOIN pg_class c ON c.oid = con.conrelid "
                    "JOIN pg_namespace n ON n.oid = c.relnamespace "
                    "JOIN LATERAL unnest(con.conkey) WITH ORDINALITY AS k(attnum, ord) ON true "
                    "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = k.attnum "
                    "WHERE con.contype = 'u' AND " + std::string(kUserSchemaFilter) +
                    " ORDER BY n.nspname, c.relname, con.conname, k.ord;");
                if (!uniqueResult.ok)
                {
                    error = uniqueResult.error;
                    return false;
                }
                for (const QueryRow& row : uniqueResult.data.rows)
                {
                    if (row.size() < 4 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value() ||
                        !row[3].has_value())
                    {
                        continue;
                    }
                    uniqueColumns[{*row[0], *row[1]}][*row[2]].push_back(*row[3]);
                }
                for (const auto& tableEntry : uniqueColumns)
                {
                    const auto found = tableIndex.find(tableEntry.first);
                    if (found == tableIndex.end())
                    {
                        continue;
                    }
                    for (const auto& constraint : tableEntry.second)
                    {
                        Detail::SnapshotUniqueKey key;
                        key.name = constraint.first;
                        key.columns = constraint.second;
                        tables[found->second].uniqueKeys.push_back(std::move(key));
                    }
                }

                const QueryResult indexResult = connection.Query(
                    "SELECT n.nspname, c.relname, idx.relname, i.indisunique, i.indisvalid, "
                    "i.indpred IS NOT NULL, i.indexprs IS NOT NULL, i.indnatts, i.indnkeyatts, am.amname, "
                    "a.attname, k.ord FROM pg_index i "
                    "JOIN pg_class c ON c.oid = i.indrelid "
                    "JOIN pg_namespace n ON n.oid = c.relnamespace "
                    "JOIN pg_class idx ON idx.oid = i.indexrelid "
                    "JOIN pg_am am ON am.oid = idx.relam "
                    "JOIN LATERAL unnest(i.indkey) WITH ORDINALITY AS k(attnum, ord) ON true "
                    "LEFT JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = k.attnum "
                    "WHERE c.relkind IN ('r', 'p', 'm') AND " + std::string(kUserSchemaFilter) +
                    " AND NOT EXISTS (SELECT 1 FROM pg_inherits inh WHERE inh.inhrelid = c.oid) "
                    " AND NOT EXISTS (SELECT 1 FROM pg_constraint con WHERE con.conindid = i.indexrelid) "
                    " AND k.ord <= i.indnkeyatts "
                    "ORDER BY n.nspname, c.relname, idx.relname, k.ord;");
                if (!indexResult.ok)
                {
                    error = indexResult.error;
                    return false;
                }
                std::map<std::pair<std::string, std::string>, std::map<std::string, IndexBuild>> indexes;
                for (const QueryRow& row : indexResult.data.rows)
                {
                    if (row.size() < 11 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value())
                    {
                        continue;
                    }
                    IndexBuild& build = indexes[{*row[0], *row[1]}][*row[2]];
                    build.unique = row[3].has_value() && *row[3] == "t";
                    build.valid = row[4].has_value() && *row[4] == "t";
                    build.partial = row[5].has_value() && *row[5] == "t";
                    build.expression = row[6].has_value() && *row[6] == "t";
                    std::size_t natts = 0;
                    std::size_t keyAtts = 0;
                    ParseSize(row, 7, natts);
                    ParseSize(row, 8, keyAtts);
                    build.included = natts > keyAtts;
                    build.method = row[9].has_value() ? Lower(*row[9]) : std::string();
                    if (!row[10].has_value() || row[10]->empty())
                    {
                        build.expression = true;
                    }
                    else
                    {
                        build.columns.push_back(*row[10]);
                    }
                }
                for (const auto& tableEntry : indexes)
                {
                    const auto found = tableIndex.find(tableEntry.first);
                    if (found == tableIndex.end())
                    {
                        continue;
                    }
                    Detail::SnapshotTable& table = tables[found->second];
                    for (const auto& indexEntry : tableEntry.second)
                    {
                        const IndexBuild& index = indexEntry.second;
                        std::string reason;
                        if (!index.valid)
                        {
                            reason = "索引无效";
                        }
                        else if (index.partial)
                        {
                            reason = "部分索引";
                        }
                        else if (index.expression)
                        {
                            reason = "表达式索引";
                        }
                        else if (index.included)
                        {
                            reason = "包含 INCLUDE 列";
                        }
                        else if (index.method != "btree")
                        {
                            reason = "非 btree 索引（" + index.method + "）";
                        }
                        if (!reason.empty())
                        {
                            warnings.push_back("PostgreSQL 表 " + table.schema + "." + table.name + " 的索引 " +
                                               indexEntry.first + " 属于" + reason + "，无法完整映射，已跳过");
                            continue;
                        }
                        if (index.columns.empty())
                        {
                            continue;
                        }
                        Detail::SnapshotIndex snapshotIndex;
                        snapshotIndex.name = indexEntry.first;
                        snapshotIndex.columns = index.columns;
                        snapshotIndex.unique = index.unique;
                        table.indexes.push_back(std::move(snapshotIndex));
                    }
                }
                return true;
            }

            bool ExtractObjects(Sql::Connection& connection, std::vector<Detail::SnapshotObject>& objects,
                                std::string& error) const override
            {
                objects.clear();
                const QueryResult views = connection.Query(
                    "SELECT n.nspname, c.relname, pg_get_viewdef(c.oid, true) FROM pg_class c "
                    "JOIN pg_namespace n ON n.oid = c.relnamespace "
                    "WHERE c.relkind = 'v' AND " + std::string(kUserSchemaFilter) +
                    " AND NOT EXISTS (SELECT 1 FROM pg_depend d WHERE d.objid = c.oid AND d.deptype = 'e') "
                    "ORDER BY n.nspname, c.relname;");
                if (!views.ok)
                {
                    error = views.error;
                    return false;
                }
                for (const QueryRow& row : views.data.rows)
                {
                    if (row.size() < 3 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value())
                    {
                        continue;
                    }
                    Detail::SnapshotObject object;
                    object.kind = Detail::SnapshotObjectKind::View;
                    object.schema = *row[0];
                    object.name = *row[1];
                    object.definition = "CREATE VIEW " + QualifiedName(object.schema, object.name) + " AS " +
                                        Trim(*row[2]);
                    if (!object.definition.empty() && object.definition.back() != ';')
                    {
                        object.definition += ";";
                    }
                    objects.push_back(std::move(object));
                }

                const QueryResult triggers = connection.Query(
                    "SELECT n.nspname, c.relname, t.tgname, pg_get_triggerdef(t.oid, true) "
                    "FROM pg_trigger t JOIN pg_class c ON c.oid = t.tgrelid "
                    "JOIN pg_namespace n ON n.oid = c.relnamespace "
                    "WHERE NOT t.tgisinternal AND " + std::string(kUserSchemaFilter) +
                    " AND NOT EXISTS (SELECT 1 FROM pg_inherits inh WHERE inh.inhrelid = c.oid) "
                    " AND NOT EXISTS (SELECT 1 FROM pg_depend d WHERE d.objid = t.oid AND d.deptype = 'e') "
                    "ORDER BY n.nspname, c.relname, t.tgname;");
                if (!triggers.ok)
                {
                    error = triggers.error;
                    return false;
                }
                for (const QueryRow& row : triggers.data.rows)
                {
                    if (row.size() < 4 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value() ||
                        !row[3].has_value())
                    {
                        continue;
                    }
                    Detail::SnapshotObject object;
                    object.kind = Detail::SnapshotObjectKind::Trigger;
                    object.schema = *row[0];
                    object.name = *row[2];
                    object.definition = *row[3];
                    objects.push_back(std::move(object));
                }

                const QueryResult routines = connection.Query(
                    "SELECT n.nspname, p.proname, p.prokind, pg_get_functiondef(p.oid) FROM pg_proc p "
                    "JOIN pg_namespace n ON n.oid = p.pronamespace "
                    "WHERE p.prokind IN ('f', 'p') AND " + std::string(kUserSchemaFilter) +
                    " AND NOT EXISTS (SELECT 1 FROM pg_depend d WHERE d.objid = p.oid AND d.deptype = 'e') "
                    "ORDER BY n.nspname, p.proname, p.oid;");
                if (!routines.ok)
                {
                    error = routines.error;
                    return false;
                }
                for (const QueryRow& row : routines.data.rows)
                {
                    if (row.size() < 4 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value() ||
                        !row[3].has_value())
                    {
                        continue;
                    }
                    Detail::SnapshotObject object;
                    object.kind = *row[2] == "p" ? Detail::SnapshotObjectKind::Procedure
                                                 : Detail::SnapshotObjectKind::Function;
                    object.schema = *row[0];
                    object.name = *row[1];
                    object.definition = *row[3];
                    objects.push_back(std::move(object));
                }
                return true;
            }

            std::string BuildDataSelectSql(const Detail::SnapshotTable& table, const std::string& schema,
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
                        sql += "encode(" + identifier + ", 'hex')";
                    }
                    else if (column.type == DbType::Boolean)
                    {
                        sql += "CASE WHEN " + identifier + " IS NULL THEN NULL WHEN " + identifier +
                               " THEN '1' ELSE '0' END";
                    }
                    else if (column.type == DbType::Bit)
                    {
                        sql += identifier + "::text";
                    }
                    else
                    {
                        sql += identifier;
                    }
                }
                sql += " FROM " + QualifiedName(schema, name);
                return sql;
            }

            std::string QuoteIdentifier(const std::string& identifier) const override
            {
                return QuoteIdentifierText(identifier);
            }

            bool TargetSupportsSchemas() const override
            {
                return true;
            }

            std::string TargetDefaultSchema() const override
            {
                return "public";
            }

            std::string BuildCreateSchemaSql(const std::string& schema) const override
            {
                return "CREATE SCHEMA " + QuoteIdentifier(schema) + ";";
            }

            std::size_t MaxIdentifierLength() const override
            {
                return 63;
            }

            std::string BuildCreateTableSql(const Detail::SnapshotTable& table, const std::string& targetSchema,
                                            const std::string& targetTable, bool sameEngine,
                                            std::vector<std::string>& warnings) const override
            {
                std::vector<MappedType> mapped;
                mapped.reserve(table.columns.size());
                for (const Detail::SnapshotColumn& column : table.columns)
                {
                    mapped.push_back(MapType(column, sameEngine, warnings));
                }
                const auto findColumn = [&table](const std::string& name) -> std::size_t
                {
                    for (std::size_t i = 0; i < table.columns.size(); ++i)
                    {
                        if (table.columns[i].name == name)
                        {
                            return i;
                        }
                    }
                    return table.columns.size();
                };

                std::vector<bool> identity(table.columns.size(), false);
                for (std::size_t i = 0; i < table.columns.size(); ++i)
                {
                    if (!table.columns[i].autoIncrement)
                    {
                        continue;
                    }
                    if (IsIdentityType(mapped[i].sql))
                    {
                        identity[i] = true;
                    }
                    else
                    {
                        warnings.push_back("PostgreSQL 表 " + table.name + " 的列 " + table.columns[i].name +
                                           " 自增属性无法使用目标类型 " + mapped[i].sql +
                                           " 创建标识列，目标仅复制显式数据");
                    }
                }

                std::string sql = "CREATE TABLE " + QualifiedName(targetSchema, targetTable) + " (";
                for (std::size_t i = 0; i < table.columns.size(); ++i)
                {
                    const Detail::SnapshotColumn& column = table.columns[i];
                    if (i > 0)
                    {
                        sql += ", ";
                    }
                    sql += QuoteIdentifier(column.name) + " " + mapped[i].sql;
                    if (!column.nullable)
                    {
                        sql += " NOT NULL";
                    }
                    if (identity[i])
                    {
                        sql += " GENERATED BY DEFAULT AS IDENTITY";
                    }
                    else if (column.hasDefault && !column.autoIncrement)
                    {
                        if (!column.defaultIsExpression)
                        {
                            if (Lower(mapped[i].sql) == "boolean")
                            {
                                std::string booleanDefault;
                                if (BooleanDefaultLiteral(column.defaultValue, booleanDefault))
                                {
                                    sql += " DEFAULT " + booleanDefault;
                                }
                                else
                                {
                                    warnings.push_back("PostgreSQL 表 " + table.name + " 的列 " + column.name +
                                                       " 布尔默认值无法映射，目标未设置默认值");
                                }
                            }
                            else
                            {
                                sql += " DEFAULT " + DefaultLiteral(column.defaultValue);
                            }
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
                                warnings.push_back("PostgreSQL 表 " + table.name + " 的列 " + column.name +
                                                   " 默认值表达式无法跨引擎映射，目标未设置默认值");
                            }
                        }
                    }
                }
                if (!table.primaryKey.empty())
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
                std::size_t uniqueOrdinal = 0;
                for (const Detail::SnapshotUniqueKey& key : table.uniqueKeys)
                {
                    if (key.columns.empty())
                    {
                        continue;
                    }
                    bool valid = true;
                    for (const std::string& columnName : key.columns)
                    {
                        if (findColumn(columnName) == table.columns.size())
                        {
                            warnings.push_back("PostgreSQL 表 " + table.name + " 的唯一约束 " + key.name +
                                               " 引用了不存在的列 " + columnName + "，已跳过");
                            valid = false;
                            break;
                        }
                    }
                    if (!valid)
                    {
                        continue;
                    }
                    const std::string seed = targetTable + "\n" + (key.name.empty() ? key.columns.front() : key.name) +
                                             "\n" + std::to_string(uniqueOrdinal++);
                    sql += ", CONSTRAINT " + QuoteIdentifier("dbpool_uq_" + StringHash8(seed)) + " UNIQUE (";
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
                                            const std::string& targetSchema, const std::string& targetTable,
                                            std::size_t ordinal, bool,
                                            std::vector<std::string>& warnings) const override
            {
                if (index.columns.empty())
                {
                    warnings.push_back("PostgreSQL 索引 " + index.name + " 没有列，已跳过");
                    return {};
                }
                std::string sql = index.unique ? "CREATE UNIQUE INDEX " : "CREATE INDEX ";
                sql += QuoteIdentifier("dbpool_ix_" + std::to_string(ordinal)) + " ON " +
                       QualifiedName(targetSchema, targetTable) + " (";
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
                                       bool sameEngine, std::string& output) const override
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
                    output = "decode('" + *value + "', 'hex')";
                    return true;
                }
                if (column.type == DbType::Boolean)
                {
                    if (*value == "1" || *value == "true" || *value == "TRUE" || *value == "t")
                    {
                        output = "TRUE";
                        return true;
                    }
                    if (*value == "0" || *value == "false" || *value == "FALSE" || *value == "f")
                    {
                        output = "FALSE";
                        return true;
                    }
                    return false;
                }
                std::vector<std::string> ignoredWarnings;
                const MappedType type = MapType(column, sameEngine, ignoredWarnings);
                if (type.sql.empty())
                {
                    return false;
                }
                output = "CAST(convert_from(decode('" + HexEncode(*value) + "', 'hex'), 'UTF8') AS " +
                         type.sql + ")";
                return true;
            }

            bool BeginTableLoad(Sql::Connection&, const std::string&, const std::string&,
                                const Detail::SnapshotTable&, std::string&) const override
            {
                return true;
            }

            bool EndTableLoad(Sql::Connection& connection, const std::string& schema, const std::string& table,
                              const Detail::SnapshotTable& sourceTable, std::string& error) const override
            {
                const std::string qualified = QualifiedName(schema, table);
                for (const Detail::SnapshotColumn& column : sourceTable.columns)
                {
                    if (!column.autoIncrement)
                    {
                        continue;
                    }
                    const QueryResult sequence = connection.Query(
                        "SELECT pg_get_serial_sequence(" + QuoteString(qualified) + ", " +
                        QuoteString(column.name) + ");");
                    if (!sequence.ok)
                    {
                        error = sequence.error;
                        return false;
                    }
                    if (sequence.data.rows.empty() || sequence.data.rows[0].empty() ||
                        !sequence.data.rows[0][0].has_value() || sequence.data.rows[0][0]->empty())
                    {
                        continue;
                    }
                    const std::string sequenceName = *sequence.data.rows[0][0];
                    const std::string identifier = QuoteIdentifier(column.name);
                    const QueryResult updated = connection.Query(
                        "SELECT setval(" + QuoteString(sequenceName) + ", "
                        "GREATEST(COALESCE(MAX(" + identifier + "), 1), 1), MAX(" + identifier +
                        ") IS NOT NULL) FROM " + qualified + ";");
                    if (!updated.ok)
                    {
                        error = updated.error;
                        return false;
                    }
                }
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
                    error = "目标连接配置不是 PostgreSQL::Config";
                    return Detail::SnapshotCreateResult::Failed;
                }
                if (!IsSnapshotName(name))
                {
                    error = "PostgreSQL 快照数据库名称非法";
                    return Detail::SnapshotCreateResult::Failed;
                }
                Config adminConfig = *config;
                if (adminConfig.database.empty())
                {
                    adminConfig.database = "postgres";
                }
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 PostgreSQL 目标服务器失败";
                    return Detail::SnapshotCreateResult::Failed;
                }
                const QueryResult exists = admin->Query(
                    "SELECT datname FROM pg_database WHERE datname = " + QuoteString(name) + ";");
                if (!exists.ok)
                {
                    error = exists.error;
                    return Detail::SnapshotCreateResult::Failed;
                }
                if (!exists.data.rows.empty())
                {
                    return Detail::SnapshotCreateResult::AlreadyExists;
                }
                if (!Execute(*admin, "CREATE DATABASE " + QuoteIdentifierText(name) +
                                         " TEMPLATE template0 ENCODING 'UTF8';", error))
                {
                    return Detail::SnapshotCreateResult::Failed;
                }
                Config targetConfigCopy = *config;
                targetConfigCopy.database = name;
                std::shared_ptr<Connection> newTarget = std::make_shared<Connection>(false);
                if (!newTarget->Connect(targetConfigCopy))
                {
                    std::string ignored;
                    (void)Execute(*admin, "DROP DATABASE IF EXISTS " + QuoteIdentifierText(name) + ";", ignored);
                    error = "连接新建 PostgreSQL 快照数据库失败：" + name;
                    return Detail::SnapshotCreateResult::Failed;
                }
                target = std::move(newTarget);
                output = name;
                return Detail::SnapshotCreateResult::Success;
            }

            bool ListSnapshots(const std::any& targetConfig, std::vector<std::string>& names,
                               std::string& error) const override
            {
                names.clear();
                const Config* config = std::any_cast<Config>(&targetConfig);
                if (config == nullptr)
                {
                    error = "目标连接配置不是 PostgreSQL::Config";
                    return false;
                }
                Config adminConfig = *config;
                if (adminConfig.database.empty())
                {
                    adminConfig.database = "postgres";
                }
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 PostgreSQL 目标服务器失败";
                    return false;
                }
                const QueryResult result = admin->Query("SELECT datname FROM pg_database ORDER BY datname;");
                if (!result.ok)
                {
                    error = result.error;
                    return false;
                }
                for (const QueryRow& row : result.data.rows)
                {
                    if (!row.empty() && row[0].has_value() && IsSnapshotName(*row[0]))
                    {
                        names.push_back(*row[0]);
                    }
                }
                return true;
            }

            bool DropSnapshot(const std::any& targetConfig, const std::string& name,
                              std::string& error) const override
            {
                const Config* config = std::any_cast<Config>(&targetConfig);
                if (config == nullptr)
                {
                    error = "目标连接配置不是 PostgreSQL::Config";
                    return false;
                }
                if (!IsSnapshotName(name))
                {
                    error = "PostgreSQL 快照数据库名称非法";
                    return false;
                }
                Config adminConfig = *config;
                if (adminConfig.database.empty())
                {
                    adminConfig.database = "postgres";
                }
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 PostgreSQL 目标服务器失败";
                    return false;
                }
                std::string ignored;
                (void)Execute(*admin,
                              "SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname = " +
                                  QuoteString(name) + " AND pid <> pg_backend_pid();", ignored);
                return Execute(*admin, "DROP DATABASE IF EXISTS " + QuoteIdentifierText(name) + ";", error);
            }
        };
    } // namespace

    std::shared_ptr<Detail::DbPoolSnapshotDriver> CreateSnapshotDriver()
    {
        return std::make_shared<PostgreSQLSnapshotDriver>();
    }
} // namespace Sql::PostgreSQL
