/// @file        SQLServer/source/SQLServer_Snapshot.cpp
/// @brief       SQL Server 数据库快照驱动：提取表/约束/索引/对象并创建独立快照数据库
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "SQLServer_Snapshot.h"

#include "SQLServer_Connection.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Sql::SQLServer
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
                error = result.error.empty() ? std::string("SQL Server 执行失败") : result.error;
                return false;
            }
            return true;
        }

        std::string QuoteIdentifierText(const std::string& identifier)
        {
            std::string quoted = "[";
            for (const char ch : identifier)
            {
                if (ch == ']')
                {
                    quoted += "]]";
                }
                else
                {
                    quoted.push_back(ch);
                }
            }
            quoted += "]";
            return quoted;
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

        std::string QuoteString(const std::string& value)
        {
            std::string output = "N'";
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

        DbType SqlServerDataType(const std::string& baseType)
        {
            const std::string type = Lower(baseType);
            if (type == "bigint")
            {
                return DbType::Int64;
            }
            if (type == "int")
            {
                return DbType::Int32;
            }
            if (type == "smallint")
            {
                return DbType::Int16;
            }
            if (type == "tinyint")
            {
                return DbType::Int8;
            }
            if (type == "bit")
            {
                return DbType::Bit;
            }
            if (type == "decimal" || type == "numeric" || type == "money" || type == "smallmoney")
            {
                return DbType::Decimal;
            }
            if (type == "float")
            {
                return DbType::Double;
            }
            if (type == "real")
            {
                return DbType::Float;
            }
            if (type == "date")
            {
                return DbType::Date;
            }
            if (type == "time")
            {
                return DbType::Time;
            }
            if (type == "datetime" || type == "datetime2" || type == "smalldatetime" ||
                type == "datetimeoffset")
            {
                return DbType::DateTime;
            }
            if (type == "binary" || type == "varbinary" || type == "image" || type == "timestamp" ||
                type == "rowversion")
            {
                return DbType::Binary;
            }
            if (type == "uniqueidentifier")
            {
                return DbType::Uuid;
            }
            if (type == "char" || type == "varchar" || type == "text" || type == "nchar" ||
                type == "nvarchar" || type == "ntext" || type == "xml" || type == "sysname")
            {
                return DbType::String;
            }
            return DbType::Other;
        }

        std::string StripOuterParens(std::string text)
        {
            text = Trim(text);
            while (text.size() >= 2 && text.front() == '(' && text.back() == ')')
            {
                int depth = 0;
                bool envelope = true;
                bool inString = false;
                for (std::size_t i = 0; i < text.size(); ++i)
                {
                    if (text[i] == '\'')
                    {
                        inString = !inString;
                    }
                    if (inString)
                    {
                        continue;
                    }
                    if (text[i] == '(')
                    {
                        ++depth;
                    }
                    else if (text[i] == ')')
                    {
                        --depth;
                        if (depth == 0 && i + 1 != text.size())
                        {
                            envelope = false;
                            break;
                        }
                    }
                }
                if (!envelope || depth != 0)
                {
                    break;
                }
                text = Trim(text.substr(1, text.size() - 2));
            }
            return text;
        }

        bool ParseQuotedString(const std::string& text, std::string& value, std::size_t& after)
        {
            std::size_t start = 0;
            if (text.size() >= 2 && (text[0] == 'N' || text[0] == 'n') && text[1] == '\'')
            {
                start = 1;
            }
            if (start >= text.size() || text[start] != '\'')
            {
                return false;
            }
            value.clear();
            std::size_t i = start + 1;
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

        bool ParseDefault(const std::string& definition, QueryDefaultValue& value, bool& isExpression,
                          std::string& expressionOut)
        {
            const std::string text = StripOuterParens(definition);
            if (text.empty())
            {
                return false;
            }
            std::string stringValue;
            std::size_t after = 0;
            if (ParseQuotedString(text, stringValue, after))
            {
                if (after == text.size())
                {
                    value.hasDefault = true;
                    value.value = std::move(stringValue);
                    isExpression = false;
                    return true;
                }
            }
            const std::string upper = Upper(text);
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
            if (ParseNumericDefault(text, value))
            {
                isExpression = false;
                return true;
            }
            isExpression = true;
            expressionOut = text;
            return true;
        }

        std::string QuoteUnicodeLiteral(const QueryDefaultValue& value)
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
                return QuoteString(*text);
            }
            return "NULL";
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
                key == "SYSUTCDATETIME()" || key == "LOCALTIMESTAMP")
            {
                mapped = "SYSDATETIME()";
                return true;
            }
            if (key == "CURRENT_DATE" || key == "CURRENT_DATE()" || key == "CURDATE()")
            {
                mapped = "CAST(SYSDATETIME() AS DATE)";
                return true;
            }
            if (key == "CURRENT_TIME" || key == "CURRENT_TIME()" || key == "CURTIME()")
            {
                mapped = "CAST(SYSDATETIME() AS TIME)";
                return true;
            }
            if (key == "UUID()" || key == "NEWID()" || key == "GEN_RANDOM_UUID()" ||
                key == "UUID_GENERATE_V4()")
            {
                mapped = "NEWID()";
                return true;
            }
            return false;
        }

        struct MappedType
        {
            std::string sql;
            bool indexable = true;
        };

        MappedType MapType(const Detail::SnapshotColumn& column, bool sameEngine,
                           std::vector<std::string>& warnings)
        {
            if (sameEngine && column.builtInType && !column.nativeType.empty())
            {
                return MappedType{column.nativeType, true};
            }
            switch (column.type)
            {
            case DbType::Boolean:
                return MappedType{"BIT"};
            case DbType::Int8:
                return MappedType{"SMALLINT"};
            case DbType::Int16:
                return MappedType{column.unsignedType ? "INT" : "SMALLINT"};
            case DbType::Int32:
                return MappedType{column.unsignedType ? "BIGINT" : "INT"};
            case DbType::Int64:
                return MappedType{column.unsignedType ? "DECIMAL(20,0)" : "BIGINT"};
            case DbType::Float:
                return MappedType{"REAL"};
            case DbType::Double:
                return MappedType{"FLOAT"};
            case DbType::Decimal:
            {
                if (column.precision == 0)
                {
                    warnings.push_back("列 " + column.name + " 的 DECIMAL 未提供精度，目标使用 NVARCHAR 保留原始文本");
                    return MappedType{"NVARCHAR(128)", true};
                }
                if (column.precision > 38)
                {
                    warnings.push_back("列 " + column.name + " 的 DECIMAL 精度超过 SQL Server 上限，目标使用 NVARCHAR 保留原始文本");
                    return MappedType{"NVARCHAR(128)", true};
                }
                const std::size_t scale = std::min<std::size_t>(column.scale, column.precision);
                return MappedType{"DECIMAL(" + std::to_string(column.precision) + "," + std::to_string(scale) + ")"};
            }
            case DbType::String:
            {
                if (column.length == 0 || column.length > 4000)
                {
                    return MappedType{"NVARCHAR(MAX)", false};
                }
                return MappedType{"NVARCHAR(" + std::to_string(column.length) + ")"};
            }
            case DbType::Binary:
            {
                if (column.length == 0 || column.length > 8000)
                {
                    return MappedType{"VARBINARY(MAX)", false};
                }
                return MappedType{"VARBINARY(" + std::to_string(column.length) + ")"};
            }
            case DbType::Date:
                return MappedType{"DATE"};
            case DbType::Time:
                return MappedType{"TIME"};
            case DbType::DateTime:
                return MappedType{"DATETIME2"};
            case DbType::Json:
                warnings.push_back("列 " + column.name + " 的 JSON 按 NVARCHAR(MAX) 文本复制");
                return MappedType{"NVARCHAR(MAX)", false};
            case DbType::Uuid:
                return MappedType{"UNIQUEIDENTIFIER"};
            case DbType::Bit:
            {
                warnings.push_back("列 " + column.name + " 的 BIT 类型按位串文本复制");
                const std::size_t length = column.length > 0 ? std::min<std::size_t>(column.length, 4000) : 64;
                return MappedType{"NVARCHAR(" + std::to_string(length) + ")"};
            }
            case DbType::Null:
            case DbType::Unknown:
            case DbType::Other:
                if (!column.nativeType.empty())
                {
                    warnings.push_back("列 " + column.name + " 的原生类型 " + column.nativeType +
                                       " 无法跨引擎映射，目标使用 NVARCHAR(MAX)");
                }
                return MappedType{"NVARCHAR(MAX)", false};
            }
            return MappedType{"NVARCHAR(MAX)", false};
        }

        bool IsIdentityType(const std::string& type)
        {
            const std::string normalized = Lower(Trim(type));
            if (normalized == "tinyint" || normalized == "smallint" || normalized == "int" ||
                normalized == "bigint")
            {
                return true;
            }
            if (normalized.rfind("decimal(", 0) == 0 || normalized.rfind("numeric(", 0) == 0)
            {
                const std::size_t comma = normalized.find(',');
                const std::size_t close = normalized.find(')', comma == std::string::npos ? 0 : comma);
                if (comma == std::string::npos)
                {
                    return true;
                }
                if (close != std::string::npos)
                {
                    const std::string scale = Trim(normalized.substr(comma + 1, close - comma - 1));
                    return scale == "0";
                }
            }
            return false;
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

        /// @brief 将 UTF-8 转义为 SQL Server NVARCHAR 字面量使用的 UTF-16LE 十六进制
        bool Utf16LeHex(const std::string& input, std::string& output)
        {
            output.clear();
            static const char* digits = "0123456789abcdef";
            const auto appendUnit = [&output](std::uint16_t unit)
            {
                output.push_back(digits[(unit >> 4) & 0x0f]);
                output.push_back(digits[unit & 0x0f]);
                output.push_back(digits[(unit >> 12) & 0x0f]);
                output.push_back(digits[(unit >> 8) & 0x0f]);
            };
            std::size_t i = 0;
            while (i < input.size())
            {
                const unsigned char first = static_cast<unsigned char>(input[i]);
                std::uint32_t codePoint = 0;
                std::size_t extra = 0;
                if (first < 0x80)
                {
                    codePoint = first;
                }
                else if (first >= 0xC2 && first <= 0xDF)
                {
                    codePoint = first & 0x1F;
                    extra = 1;
                }
                else if (first >= 0xE0 && first <= 0xEF)
                {
                    codePoint = first & 0x0F;
                    extra = 2;
                }
                else if (first >= 0xF0 && first <= 0xF4)
                {
                    codePoint = first & 0x07;
                    extra = 3;
                }
                else
                {
                    return false;
                }
                if (i + extra >= input.size())
                {
                    return false;
                }
                for (std::size_t j = 1; j <= extra; ++j)
                {
                    const unsigned char next = static_cast<unsigned char>(input[i + j]);
                    if ((next & 0xC0) != 0x80)
                    {
                        return false;
                    }
                    codePoint = (codePoint << 6) | (next & 0x3F);
                }
                if ((extra == 2 && codePoint < 0x800) || (extra == 3 && codePoint < 0x10000) ||
                    (codePoint >= 0xD800 && codePoint <= 0xDFFF) || codePoint > 0x10FFFF)
                {
                    return false;
                }
                if (codePoint <= 0xFFFF)
                {
                    appendUnit(static_cast<std::uint16_t>(codePoint));
                }
                else
                {
                    codePoint -= 0x10000;
                    appendUnit(static_cast<std::uint16_t>(0xD800 + (codePoint >> 10)));
                    appendUnit(static_cast<std::uint16_t>(0xDC00 + (codePoint & 0x3FF)));
                }
                i += extra + 1;
            }
            return true;
        }

        std::string ConnectionStringServer(const std::string& connectionString)
        {
            std::size_t position = 0;
            while (position < connectionString.size())
            {
                while (position < connectionString.size() && (connectionString[position] == ';' ||
                                                               std::isspace(static_cast<unsigned char>(
                                                                   connectionString[position]))))
                {
                    ++position;
                }
                const std::size_t keyBegin = position;
                while (position < connectionString.size() && connectionString[position] != '=' &&
                       connectionString[position] != ';')
                {
                    ++position;
                }
                const std::string key = Lower(Trim(connectionString.substr(keyBegin, position - keyBegin)));
                if (position >= connectionString.size() || connectionString[position] == ';')
                {
                    continue;
                }
                ++position;
                while (position < connectionString.size() &&
                       std::isspace(static_cast<unsigned char>(connectionString[position])))
                {
                    ++position;
                }
                std::string value;
                if (position < connectionString.size() && connectionString[position] == '{')
                {
                    ++position;
                    while (position < connectionString.size())
                    {
                        if (connectionString[position] == '}')
                        {
                            if (position + 1 < connectionString.size() && connectionString[position + 1] == '}')
                            {
                                value.push_back('}');
                                position += 2;
                                continue;
                            }
                            ++position;
                            break;
                        }
                        value.push_back(connectionString[position++]);
                    }
                }
                else
                {
                    const std::size_t valueBegin = position;
                    while (position < connectionString.size() && connectionString[position] != ';')
                    {
                        ++position;
                    }
                    value = connectionString.substr(valueBegin, position - valueBegin);
                }
                if (key == "server" || key == "data source" || key == "address" || key == "addr")
                {
                    return Lower(Trim(value));
                }
                while (position < connectionString.size() && connectionString[position] != ';')
                {
                    ++position;
                }
            }
            return {};
        }

        std::string ServerKey(const Config& config)
        {
            if (!config.connectionString.empty())
            {
                const std::string server = ConnectionStringServer(config.connectionString);
                return server.empty() ? Lower(Trim(config.connectionString)) : server;
            }
            std::string host = Lower(Trim(config.host));
            if (host.rfind("tcp:", 0) == 0)
            {
                host = host.substr(4);
            }
            else if (host.rfind("lpc:", 0) == 0)
            {
                host = host.substr(4);
            }
            if (config.port != 0)
            {
                host += "," + std::to_string(config.port);
            }
            return host;
        }

        struct IndexBuild
        {
            bool unique = false;
            bool primary = false;
            bool uniqueConstraint = false;
            bool filtered = false;
            bool disabled = false;
            bool hypothetical = false;
            bool clustered = false;
            int type = 0;
            std::vector<std::string> columns;
        };

        class SQLServerSnapshotDriver final : public Detail::DbPoolSnapshotDriver
        {
        public:
            std::string Name() const override
            {
                return "sqlserver";
            }

            bool ValidateConfig(const std::any& connectionConfig, std::string& error) const override
            {
                if (std::any_cast<Config>(&connectionConfig) == nullptr)
                {
                    error = "当前配置不是 SQLServer::Config";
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
                    error = "当前配置不是 SQLServer::Config";
                    return nullptr;
                }
                if (config->database.empty() && config->connectionString.empty())
                {
                    error = "SQL Server 快照源数据库名为空";
                    return nullptr;
                }
                std::shared_ptr<Connection> connection = std::make_shared<Connection>(false);
                if (!connection->Connect(*config))
                {
                    error = "连接 SQL Server 失败：" + config->host;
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
                const std::string sourceKey = ServerKey(*source);
                const std::string targetKey = ServerKey(*target);
                return !sourceKey.empty() && sourceKey == targetKey;
            }

            bool BeginSnapshot(Sql::Connection& connection, std::string& error) const override
            {
                if (!Execute(connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ;", error))
                {
                    return false;
                }
                return Execute(connection, "BEGIN TRANSACTION;", error);
            }

            bool EndSnapshot(Sql::Connection& connection, bool commit, std::string& error) const override
            {
                return Execute(connection, commit ? "COMMIT TRANSACTION;" : "ROLLBACK TRANSACTION;", error);
            }

            bool ExtractTables(Sql::Connection& connection, std::vector<Detail::SnapshotTable>& tables,
                               std::vector<std::string>& warnings, std::string& error) const override
            {
                tables.clear();
                const QueryResult tableResult = connection.Query(
                    "SELECT s.name, t.name, t.temporal_type FROM sys.tables t "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "WHERE t.is_ms_shipped = 0 ORDER BY s.name, t.name;");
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
                    if (row.size() > 2 && row[2].has_value() && *row[2] != "0")
                    {
                        warnings.push_back("SQL Server 时态表 " + table.schema + "." + table.name +
                                           " 将按普通表复制，不会保留系统版本历史语义");
                    }
                    tableIndex[{table.schema, table.name}] = tables.size();
                    tables.push_back(std::move(table));
                }

                const QueryResult columnResult = connection.Query(
                    "SELECT s.name, t.name, c.name, ty.name, bt.name, ty.is_user_defined, ty.is_assembly_type, "
                    "c.max_length, c.precision, c.scale, c.is_nullable, c.is_identity, c.is_computed, dc.definition "
                    "FROM sys.tables t JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "JOIN sys.columns c ON c.object_id = t.object_id "
                    "JOIN sys.types ty ON ty.user_type_id = c.user_type_id "
                    "LEFT JOIN sys.types bt ON bt.user_type_id = ty.system_type_id "
                    "LEFT JOIN sys.default_constraints dc ON dc.parent_object_id = t.object_id "
                    "AND dc.parent_column_id = c.column_id "
                    "WHERE t.is_ms_shipped = 0 AND c.is_hidden = 0 "
                    "ORDER BY s.name, t.name, c.column_id;");
                if (!columnResult.ok)
                {
                    error = columnResult.error;
                    return false;
                }
                for (const QueryRow& row : columnResult.data.rows)
                {
                    if (row.size() < 13 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value())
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
                    const std::string baseType = row[4].has_value() ? Lower(*row[4]) : typeName;
                    column.type = SqlServerDataType(baseType.empty() ? typeName : baseType);
                    column.builtInType = !(row[5].has_value() && *row[5] == "1") &&
                                         !(row[6].has_value() && *row[6] == "1");
                    const long long rawLength = ParseSignedLength(row, 7);
                    const std::size_t signedLength = rawLength > 0 ? static_cast<std::size_t>(rawLength) : 0;
                    const std::size_t precision = ParseSignedNumber(row, 8);
                    const std::size_t scale = ParseSignedNumber(row, 9);
                    column.precision = precision;
                    column.scale = static_cast<unsigned int>(std::min<std::size_t>(
                        scale, static_cast<std::size_t>(std::numeric_limits<unsigned int>::max())));
                    if (typeName == "nchar" || typeName == "nvarchar")
                    {
                        column.length = signedLength > 0 ? signedLength / 2 : 0;
                    }
                    else if (typeName == "char" || typeName == "varchar" || typeName == "binary" ||
                             typeName == "varbinary")
                    {
                        column.length = signedLength;
                    }
                    column.nullable = !(row[10].has_value() && *row[10] == "0");
                    column.autoIncrement = row[11].has_value() && *row[11] == "1";
                    const bool computed = row[12].has_value() && *row[12] == "1";
                    column.unsignedType = typeName == "tinyint";

                    std::string nativeType = typeName;
                    if (typeName == "nchar" || typeName == "nvarchar" || typeName == "char" ||
                        typeName == "varchar")
                    {
                        nativeType += rawLength < 0
                                          ? "(max)"
                                          : "(" + std::to_string(typeName[0] == 'n' ? signedLength / 2
                                                                                    : signedLength) +
                                                ")";
                    }
                    else if (typeName == "binary" || typeName == "varbinary")
                    {
                        nativeType += rawLength < 0 ? "(max)" : "(" + std::to_string(signedLength) + ")";
                    }
                    else if (typeName == "decimal" || typeName == "numeric")
                    {
                        nativeType += "(" + std::to_string(precision) + "," + std::to_string(scale) + ")";
                    }
                    else if (typeName == "datetime2" || typeName == "datetimeoffset" || typeName == "time")
                    {
                        nativeType += "(" + std::to_string(scale) + ")";
                    }
                    column.nativeType = nativeType;

                    if (computed)
                    {
                        warnings.push_back("SQL Server 表 " + table.schema + "." + table.name + " 的计算列 " +
                                           column.name + " 将按普通列复制，不会保留计算表达式");
                    }
                    if (!column.builtInType)
                    {
                        warnings.push_back("SQL Server 表 " + table.schema + "." + table.name + " 的列 " +
                                           column.name + " 使用用户定义类型 " + typeName +
                                           "，目标按通用类型复制");
                    }
                    if (!computed && row.size() > 13 && row[13].has_value())
                    {
                        bool isExpression = false;
                        std::string expressionOut;
                        if (ParseDefault(*row[13], column.defaultValue, isExpression, expressionOut))
                        {
                            column.hasDefault = true;
                            column.defaultIsExpression = isExpression;
                            if (isExpression)
                            {
                                column.defaultExpression = expressionOut;
                            }
                        }
                    }
                    table.columns.push_back(std::move(column));
                }

                const QueryResult primaryResult = connection.Query(
                    "SELECT s.name, t.name, c.name, kc.key_ordinal FROM sys.key_constraints kc "
                    "JOIN sys.tables t ON t.object_id = kc.parent_object_id "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "JOIN sys.index_columns ic ON ic.object_id = kc.parent_object_id "
                    "AND ic.index_id = kc.unique_index_id "
                    "JOIN sys.columns c ON c.object_id = ic.object_id AND c.column_id = ic.column_id "
                    "WHERE kc.type = 'PK' AND t.is_ms_shipped = 0 "
                    "ORDER BY s.name, t.name, kc.name, kc.key_ordinal;");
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

                const QueryResult uniqueResult = connection.Query(
                    "SELECT s.name, t.name, kc.name, c.name, kc.key_ordinal FROM sys.key_constraints kc "
                    "JOIN sys.tables t ON t.object_id = kc.parent_object_id "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "JOIN sys.index_columns ic ON ic.object_id = kc.parent_object_id "
                    "AND ic.index_id = kc.unique_index_id "
                    "JOIN sys.columns c ON c.object_id = ic.object_id AND c.column_id = ic.column_id "
                    "WHERE kc.type = 'UQ' AND t.is_ms_shipped = 0 "
                    "ORDER BY s.name, t.name, kc.name, kc.key_ordinal;");
                if (!uniqueResult.ok)
                {
                    error = uniqueResult.error;
                    return false;
                }
                std::map<std::pair<std::string, std::string>, std::map<std::string, std::vector<std::string>>>
                    uniqueColumns;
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
                    "SELECT s.name, t.name, i.name, i.is_unique, i.is_primary_key, i.is_unique_constraint, "
                    "i.type, i.has_filter, i.is_disabled, i.is_hypothetical, c.name, ic.is_included_column "
                    "FROM sys.indexes i JOIN sys.tables t ON t.object_id = i.object_id "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "JOIN sys.index_columns ic ON ic.object_id = i.object_id AND ic.index_id = i.index_id "
                    "JOIN sys.columns c ON c.object_id = ic.object_id AND c.column_id = ic.column_id "
                    "WHERE t.is_ms_shipped = 0 AND i.index_id > 0 AND i.name IS NOT NULL "
                    "ORDER BY s.name, t.name, i.name, ic.key_ordinal, ic.index_column_id;");
                if (!indexResult.ok)
                {
                    error = indexResult.error;
                    return false;
                }
                std::map<std::pair<std::string, std::string>, std::map<std::string, IndexBuild>> indexes;
                for (const QueryRow& row : indexResult.data.rows)
                {
                    if (row.size() < 12 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value())
                    {
                        continue;
                    }
                    IndexBuild& build = indexes[{*row[0], *row[1]}][*row[2]];
                    build.unique = row[3].has_value() && *row[3] == "1";
                    build.primary = row[4].has_value() && *row[4] == "1";
                    build.uniqueConstraint = row[5].has_value() && *row[5] == "1";
                    build.type = row[6].has_value() ? std::atoi(row[6]->c_str()) : 0;
                    build.clustered = build.type == 1;
                    build.filtered = row[7].has_value() && *row[7] != "0";
                    build.disabled = row[8].has_value() && *row[8] != "0";
                    build.hypothetical = row[9].has_value() && *row[9] != "0";
                    const bool included = row[11].has_value() && *row[11] != "0";
                    if (!included && row[10].has_value())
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
                        if (index.primary || index.uniqueConstraint)
                        {
                            continue;
                        }
                        std::string reason;
                        if (index.filtered)
                        {
                            reason = "筛选索引";
                        }
                        else if (index.disabled)
                        {
                            reason = "已禁用索引";
                        }
                        else if (index.hypothetical)
                        {
                            reason = "假设索引";
                        }
                        else if (index.type != 1 && index.type != 2)
                        {
                            reason = "非行存储 B-tree 索引";
                        }
                        if (!reason.empty())
                        {
                            warnings.push_back("SQL Server 表 " + table.schema + "." + table.name + " 的索引 " +
                                               indexEntry.first + " 属于" + reason + "，无法完整映射，已跳过");
                            continue;
                        }
                        if (index.columns.empty())
                        {
                            continue;
                        }
                        if (index.clustered)
                        {
                            warnings.push_back("SQL Server 表 " + table.schema + "." + table.name +
                                               " 的聚集索引 " + indexEntry.first + " 将按非聚集索引复制");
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
                const QueryResult result = connection.Query(
                    "SELECT s.name, o.name, o.type, m.definition FROM sys.objects o "
                    "JOIN sys.schemas s ON s.schema_id = o.schema_id "
                    "JOIN sys.sql_modules m ON m.object_id = o.object_id "
                    "WHERE o.is_ms_shipped = 0 AND o.type IN ('V', 'TR', 'P', 'FN', 'IF', 'TF') "
                    "ORDER BY s.name, o.name, o.type, o.object_id;");
                if (!result.ok)
                {
                    error = result.error;
                    return false;
                }
                for (const QueryRow& row : result.data.rows)
                {
                    if (row.size() < 4 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value() ||
                        !row[3].has_value())
                    {
                        continue;
                    }
                    const std::string type = Upper(Trim(*row[2]));
                    Detail::SnapshotObject object;
                    if (type == "V")
                    {
                        object.kind = Detail::SnapshotObjectKind::View;
                    }
                    else if (type == "TR")
                    {
                        object.kind = Detail::SnapshotObjectKind::Trigger;
                    }
                    else if (type == "P")
                    {
                        object.kind = Detail::SnapshotObjectKind::Procedure;
                    }
                    else
                    {
                        object.kind = Detail::SnapshotObjectKind::Function;
                    }
                    object.schema = *row[0];
                    object.name = *row[1];
                    object.definition = Trim(*row[3]);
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
                        sql += "CONVERT(varchar(max), " + identifier + ", 2)";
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
                return "dbo";
            }

            std::string BuildCreateSchemaSql(const std::string& schema) const override
            {
                return "CREATE SCHEMA " + QuoteIdentifier(schema) + ";";
            }

            std::size_t MaxIdentifierLength() const override
            {
                return 128;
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
                bool primaryKeyUsable = !table.primaryKey.empty();
                for (const std::string& columnName : table.primaryKey)
                {
                    const std::size_t index = findColumn(columnName);
                    if (index == table.columns.size() || !mapped[index].indexable)
                    {
                        primaryKeyUsable = false;
                        break;
                    }
                }
                if (!table.primaryKey.empty() && !primaryKeyUsable)
                {
                    warnings.push_back("SQL Server 表 " + table.name +
                                       " 的主键包含目标无法索引的列，主键已跳过");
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
                    bool useIdentity = false;
                    if (column.autoIncrement)
                    {
                        if (IsIdentityType(mapped[i].sql))
                        {
                            useIdentity = true;
                        }
                        else
                        {
                            warnings.push_back("SQL Server 表 " + table.name + " 的列 " + column.name +
                                               " 自增属性无法使用目标类型 " + mapped[i].sql +
                                               " 创建 IDENTITY，目标仅复制显式数据");
                        }
                    }
                    if (useIdentity)
                    {
                        sql += " IDENTITY(1,1)";
                    }
                    if (!column.nullable)
                    {
                        sql += " NOT NULL";
                    }
                    if (column.hasDefault && !column.autoIncrement)
                    {
                        if (!column.defaultIsExpression)
                        {
                            sql += " DEFAULT " + QuoteUnicodeLiteral(column.defaultValue);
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
                                warnings.push_back("SQL Server 表 " + table.name + " 的列 " + column.name +
                                                   " 默认值表达式无法跨引擎映射，目标未设置默认值");
                            }
                        }
                    }
                }
                if (primaryKeyUsable)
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
                    if (key.columns.empty())
                    {
                        continue;
                    }
                    bool usable = true;
                    for (const std::string& columnName : key.columns)
                    {
                        const std::size_t index = findColumn(columnName);
                        if (index == table.columns.size() || !mapped[index].indexable)
                        {
                            usable = false;
                            break;
                        }
                    }
                    if (!usable)
                    {
                        warnings.push_back("SQL Server 表 " + table.name + " 的唯一约束 " + key.name +
                                           " 包含目标无法索引的列，已跳过");
                        continue;
                    }
                    const std::string seed = targetTable + "\n" + (key.name.empty() ? key.columns.front() : key.name);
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

            std::string BuildCreateIndexSql(const Detail::SnapshotTable& table, const Detail::SnapshotIndex& index,
                                            const std::string& targetSchema, const std::string& targetTable,
                                            std::size_t ordinal, bool sameEngine,
                                            std::vector<std::string>& warnings) const override
            {
                if (index.columns.empty())
                {
                    warnings.push_back("SQL Server 索引 " + index.name + " 没有列，已跳过");
                    return {};
                }
                std::vector<MappedType> mapped;
                std::vector<std::string> ignoredWarnings;
                for (const Detail::SnapshotColumn& column : table.columns)
                {
                    mapped.push_back(MapType(column, sameEngine, ignoredWarnings));
                }
                for (const std::string& columnName : index.columns)
                {
                    bool found = false;
                    for (std::size_t i = 0; i < table.columns.size(); ++i)
                    {
                        if (table.columns[i].name == columnName)
                        {
                            found = true;
                            if (!mapped[i].indexable)
                            {
                                warnings.push_back("SQL Server 表 " + table.name + " 的索引 " + index.name +
                                                   " 包含目标无法索引的列 " + columnName + "，已跳过");
                                return {};
                            }
                            break;
                        }
                    }
                    if (!found)
                    {
                        warnings.push_back("SQL Server 表 " + table.name + " 的索引 " + index.name +
                                           " 引用了不存在的列 " + columnName + "，已跳过");
                        return {};
                    }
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
                    if ((value->size() % 2) != 0)
                    {
                        return false;
                    }
                    for (const unsigned char ch : *value)
                    {
                        if (!std::isxdigit(ch))
                        {
                            return false;
                        }
                    }
                    output = "0x" + *value;
                    return true;
                }
                if (column.type == DbType::Boolean)
                {
                    if (*value == "1" || *value == "true" || *value == "TRUE" || *value == "t")
                    {
                        output = "1";
                        return true;
                    }
                    if (*value == "0" || *value == "false" || *value == "FALSE" || *value == "f")
                    {
                        output = "0";
                        return true;
                    }
                    return false;
                }
                std::string hex;
                if (!Utf16LeHex(*value, hex))
                {
                    return false;
                }
                std::vector<std::string> ignoredWarnings;
                const MappedType type = MapType(column, sameEngine, ignoredWarnings);
                if (type.sql.empty())
                {
                    return false;
                }
                output = "CAST(CONVERT(NVARCHAR(MAX), 0x" + hex + ") AS " + type.sql + ")";
                return true;
            }

            bool BeginTableLoad(Sql::Connection& connection, const std::string& schema, const std::string& table,
                                const Detail::SnapshotTable& sourceTable, std::string& error) const override
            {
                for (const Detail::SnapshotColumn& column : sourceTable.columns)
                {
                    if (column.autoIncrement)
                    {
                        return Execute(connection, "SET IDENTITY_INSERT " + QualifiedName(schema, table) + " ON;",
                                       error);
                    }
                }
                return true;
            }

            bool EndTableLoad(Sql::Connection& connection, const std::string& schema, const std::string& table,
                              const Detail::SnapshotTable& sourceTable, std::string& error) const override
            {
                for (const Detail::SnapshotColumn& column : sourceTable.columns)
                {
                    if (column.autoIncrement)
                    {
                        return Execute(connection, "SET IDENTITY_INSERT " + QualifiedName(schema, table) + " OFF;",
                                       error);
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
                    error = "目标连接配置不是 SQLServer::Config";
                    return Detail::SnapshotCreateResult::Failed;
                }
                if (!IsSnapshotName(name))
                {
                    error = "SQL Server 快照数据库名称非法";
                    return Detail::SnapshotCreateResult::Failed;
                }
                Config adminConfig = *config;
                if (adminConfig.database.empty() && adminConfig.connectionString.empty())
                {
                    adminConfig.database = "master";
                }
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 SQL Server 目标服务器失败";
                    return Detail::SnapshotCreateResult::Failed;
                }
                const QueryResult exists =
                    admin->Query("SELECT name FROM sys.databases WHERE name = " + QuoteString(name) + ";");
                if (!exists.ok)
                {
                    error = exists.error;
                    return Detail::SnapshotCreateResult::Failed;
                }
                if (!exists.data.rows.empty())
                {
                    return Detail::SnapshotCreateResult::AlreadyExists;
                }
                if (!Execute(*admin, "CREATE DATABASE " + QuoteIdentifierText(name) + ";", error))
                {
                    return Detail::SnapshotCreateResult::Failed;
                }
                if (!Execute(*admin, "USE " + QuoteIdentifierText(name) + ";", error))
                {
                    std::string ignored;
                    (void)Execute(*admin, "DROP DATABASE " + QuoteIdentifierText(name) + ";", ignored);
                    return Detail::SnapshotCreateResult::Failed;
                }
                target = std::move(admin);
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
                    error = "目标连接配置不是 SQLServer::Config";
                    return false;
                }
                Config adminConfig = *config;
                if (adminConfig.database.empty() && adminConfig.connectionString.empty())
                {
                    adminConfig.database = "master";
                }
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 SQL Server 目标服务器失败";
                    return false;
                }
                const QueryResult result = admin->Query("SELECT name FROM sys.databases ORDER BY name;");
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
                    error = "目标连接配置不是 SQLServer::Config";
                    return false;
                }
                if (!IsSnapshotName(name))
                {
                    error = "SQL Server 快照数据库名称非法";
                    return false;
                }
                Config adminConfig = *config;
                if (adminConfig.database.empty() && adminConfig.connectionString.empty())
                {
                    adminConfig.database = "master";
                }
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 SQL Server 目标服务器失败";
                    return false;
                }
                const QueryResult exists =
                    admin->Query("SELECT name FROM sys.databases WHERE name = " + QuoteString(name) + ";");
                if (!exists.ok)
                {
                    error = exists.error;
                    return false;
                }
                if (exists.data.rows.empty())
                {
                    return true;
                }
                std::string ignored;
                (void)Execute(*admin, "ALTER DATABASE " + QuoteIdentifierText(name) +
                                         " SET SINGLE_USER WITH ROLLBACK IMMEDIATE;", ignored);
                return Execute(*admin, "DROP DATABASE " + QuoteIdentifierText(name) + ";", error);
            }

        private:
            static long long ParseSignedLength(const QueryRow& row, std::size_t index)
            {
                if (index >= row.size() || !row[index].has_value() || row[index]->empty())
                {
                    return 0;
                }
                try
                {
                    return std::stoll(*row[index]);
                }
                catch (...)
                {
                    return 0;
                }
            }

            static std::size_t ParseSignedNumber(const QueryRow& row, std::size_t index)
            {
                if (index >= row.size() || !row[index].has_value() || row[index]->empty())
                {
                    return 0;
                }
                try
                {
                    const long long parsed = std::stoll(*row[index]);
                    if (parsed <= 0)
                    {
                        return 0;
                    }
                    return static_cast<std::size_t>(parsed);
                }
                catch (...)
                {
                    return 0;
                }
            }
        };
    } // namespace

    std::shared_ptr<Detail::DbPoolSnapshotDriver> CreateSnapshotDriver()
    {
        return std::make_shared<SQLServerSnapshotDriver>();
    }
} // namespace Sql::SQLServer
