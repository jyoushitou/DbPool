/// @file        MySQL/source/MySQL_Snapshot.cpp
/// @brief       MySQL 数据库快照驱动：读取表/约束/索引/对象，并创建或删除独立快照数据库
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "MySQL_Snapshot.h"

#include "MySQL_Connection.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Sql::MySQL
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

        bool Contains(const std::string& text, const char* token)
        {
            return text.find(token) != std::string::npos;
        }

        bool Execute(Sql::Connection& connection, const std::string& sql, std::string& error)
        {
            const QueryResult result = connection.Query(sql);
            if (!result.ok)
            {
                error = result.error.empty() ? std::string("MySQL 执行失败") : result.error;
                return false;
            }
            return true;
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

        std::string QuoteString(const std::string& value)
        {
            std::string output = "'";
            for (const char ch : value)
            {
                switch (ch)
                {
                case '\0':
                    output += "\\0";
                    break;
                case '\n':
                    output += "\\n";
                    break;
                case '\r':
                    output += "\\r";
                    break;
                case '\\':
                    output += "\\\\";
                    break;
                case '\'':
                    output += "\\'";
                    break;
                case '\x1a':
                    output += "\\Z";
                    break;
                default:
                    output.push_back(ch);
                    break;
                }
            }
            output += "'";
            return output;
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

        bool IsIntegerType(DbType type)
        {
            return type == DbType::Int8 || type == DbType::Int16 || type == DbType::Int32 ||
                   type == DbType::Int64 || type == DbType::Bit;
        }

        bool IsNumericType(DbType type)
        {
            return IsIntegerType(type) || type == DbType::Float || type == DbType::Double ||
                   type == DbType::Decimal;
        }

        DbType MySqlDataType(const std::string& dataType)
        {
            const std::string type = Lower(dataType);
            if (type == "tinyint")
            {
                return DbType::Int8;
            }
            if (type == "smallint")
            {
                return DbType::Int16;
            }
            if (type == "mediumint" || type == "int" || type == "integer")
            {
                return DbType::Int32;
            }
            if (type == "bigint")
            {
                return DbType::Int64;
            }
            if (type == "float")
            {
                return DbType::Float;
            }
            if (type == "double" || type == "real")
            {
                return DbType::Double;
            }
            if (type == "decimal" || type == "numeric")
            {
                return DbType::Decimal;
            }
            if (type == "bit")
            {
                return DbType::Bit;
            }
            if (type == "date")
            {
                return DbType::Date;
            }
            if (type == "time")
            {
                return DbType::Time;
            }
            if (type == "datetime" || type == "timestamp")
            {
                return DbType::DateTime;
            }
            if (type == "json")
            {
                return DbType::Json;
            }
            if (type == "binary" || type == "varbinary" || type == "tinyblob" || type == "blob" ||
                type == "mediumblob" || type == "longblob")
            {
                return DbType::Binary;
            }
            if (type == "char" || type == "varchar" || type == "tinytext" || type == "text" ||
                type == "mediumtext" || type == "longtext" || type == "enum" || type == "set")
            {
                return DbType::String;
            }
            if (type == "year")
            {
                return DbType::Int16;
            }
            return DbType::Other;
        }

        std::size_t FirstParenNumber(const std::string& type)
        {
            const std::size_t open = type.find('(');
            if (open == std::string::npos)
            {
                return 0;
            }
            std::size_t position = open + 1;
            while (position < type.size() && std::isspace(static_cast<unsigned char>(type[position])))
            {
                ++position;
            }
            std::size_t end = position;
            while (end < type.size() && std::isdigit(static_cast<unsigned char>(type[end])))
            {
                ++end;
            }
            if (end == position)
            {
                return 0;
            }
            try
            {
                return static_cast<std::size_t>(std::stoull(type.substr(position, end - position)));
            }
            catch (...)
            {
                return 0;
            }
        }

        std::string QuoteIdentifierText(const std::string& identifier)
        {
            std::string quoted = "`";
            for (const char ch : identifier)
            {
                if (ch == '`')
                {
                    quoted += "``";
                }
                else
                {
                    quoted.push_back(ch);
                }
            }
            quoted += "`";
            return quoted;
        }

        std::size_t FindCaseInsensitive(const std::string& text, const std::string& token)
        {
            if (token.empty() || text.size() < token.size())
            {
                return std::string::npos;
            }
            const std::string lowerText = Lower(text);
            const std::string lowerToken = Lower(token);
            return lowerText.find(lowerToken);
        }

        /// @brief 去掉 SHOW CREATE 中源服务器账号的 DEFINER 子句，避免目标服务器不存在同名账号时失败
        std::string StripDefiner(std::string sql)
        {
            const std::size_t begin = FindCaseInsensitive(sql, "DEFINER=");
            if (begin == std::string::npos)
            {
                return sql;
            }
            std::size_t position = begin + 8;
            while (position < sql.size() && std::isspace(static_cast<unsigned char>(sql[position])))
            {
                ++position;
            }
            const auto skipToken = [&sql](std::size_t& cursor)
            {
                if (cursor >= sql.size())
                {
                    return;
                }
                if (sql[cursor] == '`')
                {
                    ++cursor;
                    while (cursor < sql.size())
                    {
                        if (sql[cursor] == '`')
                        {
                            if (cursor + 1 < sql.size() && sql[cursor + 1] == '`')
                            {
                                cursor += 2;
                                continue;
                            }
                            ++cursor;
                            break;
                        }
                        ++cursor;
                    }
                }
                else
                {
                    while (cursor < sql.size() && !std::isspace(static_cast<unsigned char>(sql[cursor])) &&
                           sql[cursor] != '@')
                    {
                        ++cursor;
                    }
                }
            };
            skipToken(position);
            while (position < sql.size() && std::isspace(static_cast<unsigned char>(sql[position])))
            {
                ++position;
            }
            if (position < sql.size() && sql[position] == '@')
            {
                ++position;
                while (position < sql.size() && std::isspace(static_cast<unsigned char>(sql[position])))
                {
                    ++position;
                }
                skipToken(position);
            }
            if (position <= begin || position > sql.size())
            {
                return sql;
            }
            sql.erase(begin, position - begin);
            while (begin < sql.size() && std::isspace(static_cast<unsigned char>(sql[begin])) &&
                   begin > 0 && std::isspace(static_cast<unsigned char>(sql[begin - 1])))
            {
                sql.erase(begin, 1);
            }
            return sql;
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
                mapped = "UUID()";
                return true;
            }
            return false;
        }

        struct MappedType
        {
            std::string sql;
            bool indexable = false;
        };

        MappedType MapType(const Detail::SnapshotColumn& column, bool sameEngine,
                           std::vector<std::string>& warnings)
        {
            MappedType result;
            if (column.type == DbType::Bit)
            {
                warnings.push_back("列 " + column.name + " 的 BIT 类型按位串文本复制（目标使用 VARCHAR）");
                const std::size_t length = column.length > 0 ? std::min<std::size_t>(column.length, 16383) : 64;
                result.sql = "VARCHAR(" + std::to_string(length) + ")";
                result.indexable = length <= 768;
                return result;
            }
            if (sameEngine && !column.nativeType.empty())
            {
                result.sql = column.nativeType;
                const std::string type = Lower(Trim(column.nativeType));
                if (type.rfind("longtext", 0) == 0 || type.rfind("mediumtext", 0) == 0 ||
                    type.rfind("tinytext", 0) == 0 || type.rfind("text", 0) == 0 ||
                    type.rfind("longblob", 0) == 0 || type.rfind("mediumblob", 0) == 0 ||
                    type.rfind("blob", 0) == 0 || type.rfind("tinyblob", 0) == 0 ||
                    type.rfind("json", 0) == 0 || type.rfind("geometry", 0) == 0)
                {
                    result.indexable = false;
                }
                else if (type.rfind("varchar", 0) == 0 || type.rfind("char", 0) == 0)
                {
                    const std::size_t length = FirstParenNumber(type);
                    result.indexable = length == 0 || length <= 768;
                }
                else if (type.rfind("varbinary", 0) == 0 || type.rfind("binary", 0) == 0)
                {
                    const std::size_t length = FirstParenNumber(type);
                    result.indexable = length == 0 || length <= 3072;
                }
                else
                {
                    result.indexable = true;
                }
                return result;
            }

            switch (column.type)
            {
            case DbType::Boolean:
                result.sql = "TINYINT(1)";
                result.indexable = true;
                break;
            case DbType::Int8:
                result.sql = column.unsignedType ? "TINYINT UNSIGNED" : "TINYINT";
                result.indexable = true;
                break;
            case DbType::Int16:
                result.sql = column.unsignedType ? "SMALLINT UNSIGNED" : "SMALLINT";
                result.indexable = true;
                break;
            case DbType::Int32:
                result.sql = column.unsignedType ? "INT UNSIGNED" : "INT";
                result.indexable = true;
                break;
            case DbType::Int64:
                result.sql = column.unsignedType ? "BIGINT UNSIGNED" : "BIGINT";
                result.indexable = true;
                break;
            case DbType::Float:
                result.sql = "FLOAT";
                result.indexable = true;
                break;
            case DbType::Double:
                result.sql = "DOUBLE";
                result.indexable = true;
                break;
            case DbType::Decimal:
            {
                std::size_t precision = column.precision > 0 ? column.precision : 38;
                if (precision > 65)
                {
                    warnings.push_back("列 " + column.name + " 的 DECIMAL 精度超过 MySQL 上限，目标截断为 65");
                    precision = 65;
                }
                std::size_t scale = std::min<std::size_t>(column.scale, 30);
                if (scale > precision)
                {
                    scale = precision;
                }
                result.sql = "DECIMAL(" + std::to_string(precision) + "," + std::to_string(scale) + ")";
                result.indexable = true;
                break;
            }
            case DbType::String:
            {
                if (column.length == 0)
                {
                    result.sql = "LONGTEXT";
                    result.indexable = false;
                }
                else if (column.length > 4096)
                {
                    result.sql = "LONGTEXT";
                    result.indexable = false;
                }
                else
                {
                    result.sql = "VARCHAR(" + std::to_string(column.length) + ")";
                    result.indexable = column.length <= 768;
                }
                break;
            }
            case DbType::Binary:
            {
                if (column.length == 0 || column.length > 65535)
                {
                    result.sql = "LONGBLOB";
                    result.indexable = false;
                }
                else
                {
                    result.sql = "VARBINARY(" + std::to_string(column.length) + ")";
                    result.indexable = column.length <= 3072;
                }
                break;
            }
            case DbType::Date:
                result.sql = "DATE";
                result.indexable = true;
                break;
            case DbType::Time:
                result.sql = "TIME";
                result.indexable = true;
                break;
            case DbType::DateTime:
                result.sql = "DATETIME";
                result.indexable = true;
                break;
            case DbType::Json:
                result.sql = "JSON";
                result.indexable = false;
                break;
            case DbType::Uuid:
                result.sql = "CHAR(36)";
                result.indexable = true;
                break;
            case DbType::Null:
            case DbType::Unknown:
            case DbType::Other:
                if (!column.nativeType.empty())
                {
                    warnings.push_back("列 " + column.name + " 的原生类型 " + column.nativeType +
                                       " 无法映射，目标使用 LONGTEXT");
                }
                result.sql = "LONGTEXT";
                result.indexable = false;
                break;
            }
            return result;
        }

        struct IndexBuild
        {
            bool unique = false;
            bool primary = false;
            bool prefix = false;
            bool expression = false;
            std::vector<std::string> columns;
        };

        bool TestColumnFlags(const QueryRow& row, std::size_t index, const std::string& value)
        {
            return index < row.size() && row[index].has_value() && *row[index] == value;
        }

        class MySQLSnapshotDriver final : public Detail::DbPoolSnapshotDriver
        {
        public:
            std::string Name() const override
            {
                return "mysql";
            }

            bool ValidateConfig(const std::any& connectionConfig, std::string& error) const override
            {
                if (std::any_cast<Config>(&connectionConfig) == nullptr)
                {
                    error = "当前配置不是 MySQL::Config";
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
                    error = "当前配置不是 MySQL::Config";
                    return nullptr;
                }
                if (config->database.empty())
                {
                    error = "MySQL 快照源数据库名为空";
                    return nullptr;
                }
                std::shared_ptr<Connection> connection = std::make_shared<Connection>(false);
                if (!connection->Connect(*config))
                {
                    error = "连接 MySQL 失败：" + config->host + ":" + std::to_string(config->port);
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
                    if (host.empty() || host == "localhost")
                    {
                        host = "127.0.0.1";
                    }
                    return host;
                };
                const unsigned short sourcePort = source->port == 0 ? 3306 : source->port;
                const unsigned short targetPort = target->port == 0 ? 3306 : target->port;
                return normalizeHost(source->host) == normalizeHost(target->host) && sourcePort == targetPort;
            }

            bool BeginSnapshot(Sql::Connection& connection, std::string& error) const override
            {
                if (!Execute(connection, "SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ;", error))
                {
                    return false;
                }
                return Execute(connection, "START TRANSACTION WITH CONSISTENT SNAPSHOT;", error);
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
                    "SELECT table_name, engine FROM information_schema.tables "
                    "WHERE table_schema = DATABASE() AND table_type = 'BASE TABLE' ORDER BY table_name;");
                if (!tableResult.ok)
                {
                    error = tableResult.error;
                    return false;
                }
                std::unordered_map<std::string, std::size_t> tableIndex;
                for (const QueryRow& row : tableResult.data.rows)
                {
                    if (row.empty() || !row[0].has_value() || row[0]->empty())
                    {
                        continue;
                    }
                    Detail::SnapshotTable table;
                    table.name = *row[0];
                    tableIndex[table.name] = tables.size();
                    if (row.size() > 1 && row[1].has_value() && !row[1]->empty())
                    {
                        const std::string engine = Lower(*row[1]);
                        if (engine != "innodb")
                        {
                            warnings.push_back("MySQL 表 " + table.name + " 使用 " + *row[1] +
                                               " 引擎，REPEATABLE READ 一致性快照不覆盖非事务表");
                        }
                    }
                    tables.push_back(std::move(table));
                }

                const QueryResult columnResult = connection.Query(
                    "SELECT table_name, column_name, data_type, column_type, is_nullable, extra, "
                    "character_maximum_length, numeric_precision, numeric_scale, column_default "
                    "FROM information_schema.columns WHERE table_schema = DATABASE() "
                    "ORDER BY table_name, ordinal_position;");
                if (!columnResult.ok)
                {
                    error = columnResult.error;
                    return false;
                }
                for (const QueryRow& row : columnResult.data.rows)
                {
                    if (row.size() < 10 || !row[0].has_value() || !row[1].has_value())
                    {
                        continue;
                    }
                    const auto found = tableIndex.find(*row[0]);
                    if (found == tableIndex.end())
                    {
                        continue;
                    }
                    Detail::SnapshotTable& table = tables[found->second];
                    Detail::SnapshotColumn column;
                    column.name = *row[1];
                    const std::string dataType = row[2].has_value() ? Lower(*row[2]) : std::string();
                    const std::string columnType = row[3].has_value() ? *row[3] : std::string();
                    column.nativeType = columnType;
                    column.type = MySqlDataType(dataType);
                    column.nullable = !row[4].has_value() || *row[4] != "NO";
                    const std::string extra = row[5].has_value() ? Lower(*row[5]) : std::string();
                    column.autoIncrement = Contains(extra, "auto_increment");
                    column.unsignedType = Contains(Lower(columnType), "unsigned");
                    const bool generated = Contains(extra, "virtual generated") || Contains(extra, "stored generated");
                    if (generated)
                    {
                        warnings.push_back("MySQL 表 " + table.name + " 的生成列 " + column.name +
                                           " 将按普通列复制，不会保留生成表达式");
                    }
                    ParseSize(row, 6, column.length);
                    if (column.type == DbType::Bit)
                    {
                        const std::size_t bitLength = FirstParenNumber(columnType);
                        if (bitLength > 0)
                        {
                            column.length = bitLength;
                        }
                    }
                    ParseSize(row, 7, column.precision);
                    std::size_t scale = 0;
                    if (ParseSize(row, 8, scale))
                    {
                        column.scale = static_cast<unsigned int>(std::min<std::size_t>(
                            scale, static_cast<std::size_t>(std::numeric_limits<unsigned int>::max())));
                    }

                    if (!generated && row[9].has_value())
                    {
                        column.hasDefault = true;
                        if (Contains(extra, "default_generated"))
                        {
                            column.defaultIsExpression = true;
                            column.defaultExpression = *row[9];
                        }
                        else if (column.type == DbType::Bit)
                        {
                            column.defaultValue.value = *row[9];
                        }
                        else if (IsNumericType(column.type))
                        {
                            if (!ParseNumericDefault(*row[9], column.defaultValue))
                            {
                                column.defaultValue.value = *row[9];
                            }
                        }
                        else
                        {
                            column.defaultValue.value = *row[9];
                        }
                    }
                    table.columns.push_back(std::move(column));
                }

                const QueryResult primaryResult = connection.Query(
                    "SELECT table_name, column_name FROM information_schema.key_column_usage "
                    "WHERE table_schema = DATABASE() AND constraint_name = 'PRIMARY' "
                    "ORDER BY table_name, ordinal_position;");
                if (!primaryResult.ok)
                {
                    error = primaryResult.error;
                    return false;
                }
                for (const QueryRow& row : primaryResult.data.rows)
                {
                    if (row.size() < 2 || !row[0].has_value() || !row[1].has_value())
                    {
                        continue;
                    }
                    const auto found = tableIndex.find(*row[0]);
                    if (found == tableIndex.end())
                    {
                        continue;
                    }
                    Detail::SnapshotTable& table = tables[found->second];
                    table.primaryKey.push_back(*row[1]);
                    for (Detail::SnapshotColumn& column : table.columns)
                    {
                        if (column.name == *row[1])
                        {
                            column.primaryKey = true;
                        }
                    }
                }

                std::unordered_map<std::string, std::map<std::string, std::vector<std::string>>> uniqueColumns;
                const QueryResult uniqueResult = connection.Query(
                    "SELECT tc.table_name, tc.constraint_name, kcu.column_name, kcu.ordinal_position "
                    "FROM information_schema.table_constraints tc "
                    "JOIN information_schema.key_column_usage kcu "
                    "ON tc.constraint_schema = kcu.constraint_schema AND tc.constraint_name = kcu.constraint_name "
                    "AND tc.table_schema = kcu.table_schema AND tc.table_name = kcu.table_name "
                    "WHERE tc.table_schema = DATABASE() AND tc.constraint_type = 'UNIQUE' "
                    "ORDER BY tc.table_name, tc.constraint_name, kcu.ordinal_position;");
                if (!uniqueResult.ok)
                {
                    error = uniqueResult.error;
                    return false;
                }
                for (const QueryRow& row : uniqueResult.data.rows)
                {
                    if (row.size() < 3 || !row[0].has_value() || !row[1].has_value() || !row[2].has_value())
                    {
                        continue;
                    }
                    uniqueColumns[*row[0]][*row[1]].push_back(*row[2]);
                }
                std::vector<std::unordered_set<std::string>> declaredUniqueNames(tables.size());
                for (const auto& tableEntry : uniqueColumns)
                {
                    const auto found = tableIndex.find(tableEntry.first);
                    if (found == tableIndex.end())
                    {
                        continue;
                    }
                    Detail::SnapshotTable& table = tables[found->second];
                    for (const auto& constraint : tableEntry.second)
                    {
                        Detail::SnapshotUniqueKey key;
                        key.name = constraint.first;
                        key.columns = constraint.second;
                        table.uniqueKeys.push_back(std::move(key));
                        declaredUniqueNames[found->second].insert(constraint.first);
                    }
                }

                const QueryResult indexResult = connection.Query(
                    "SELECT table_name, index_name, non_unique, column_name, sub_part "
                    "FROM information_schema.statistics WHERE table_schema = DATABASE() "
                    "ORDER BY table_name, index_name, seq_in_index;");
                if (!indexResult.ok)
                {
                    error = indexResult.error;
                    return false;
                }
                std::unordered_map<std::string, std::map<std::string, IndexBuild>> indexes;
                for (const QueryRow& row : indexResult.data.rows)
                {
                    if (row.size() < 5 || !row[0].has_value() || !row[1].has_value())
                    {
                        continue;
                    }
                    IndexBuild& build = indexes[*row[0]][*row[1]];
                    build.unique = TestColumnFlags(row, 2, "0");
                    build.primary = *row[1] == "PRIMARY";
                    if (row[4].has_value() && !row[4]->empty())
                    {
                        build.prefix = true;
                    }
                    if (!row[3].has_value() || row[3]->empty())
                    {
                        build.expression = true;
                    }
                    else
                    {
                        build.columns.push_back(*row[3]);
                    }
                }

                for (std::size_t tablePosition = 0; tablePosition < tables.size(); ++tablePosition)
                {
                    Detail::SnapshotTable& table = tables[tablePosition];
                    const auto tableIndexes = indexes.find(table.name);
                    if (tableIndexes == indexes.end())
                    {
                        continue;
                    }
                    const std::map<std::string, IndexBuild>& map = tableIndexes->second;
                    std::vector<Detail::SnapshotUniqueKey> usableUniqueKeys;
                    for (const Detail::SnapshotUniqueKey& key : table.uniqueKeys)
                    {
                        const auto index = map.find(key.name);
                        const bool unmappable = index != map.end() && (index->second.prefix || index->second.expression);
                        if (unmappable)
                        {
                            warnings.push_back("MySQL 表 " + table.name + " 的唯一约束 " + key.name +
                                               (index->second.prefix ? " 使用了前缀索引" : " 使用了表达式索引") +
                                               "，无法完整映射，已跳过");
                            continue;
                        }
                        usableUniqueKeys.push_back(key);
                    }
                    table.uniqueKeys = std::move(usableUniqueKeys);
                    for (const auto& indexEntry : map)
                    {
                        const IndexBuild& index = indexEntry.second;
                        if (index.primary || declaredUniqueNames[tablePosition].count(indexEntry.first) != 0)
                        {
                            continue;
                        }
                        if (index.prefix || index.expression)
                        {
                            warnings.push_back("MySQL 表 " + table.name + " 的索引 " + indexEntry.first +
                                               (index.prefix ? " 使用了前缀索引" : " 使用了表达式索引") +
                                               "，无法完整映射，已跳过");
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
                const auto addObject = [&](Detail::SnapshotObjectKind kind, const QueryResult& names,
                                           const std::string& commandPrefix, std::string& failure) -> bool
                {
                    for (const QueryRow& row : names.data.rows)
                    {
                        if (row.empty() || !row[0].has_value() || row[0]->empty())
                        {
                            continue;
                        }
                        const std::string name = *row[0];
                        const QueryResult created =
                            connection.Query(commandPrefix + " " + QuoteIdentifierText(name) + ";");
                        if (!created.ok)
                        {
                            failure = created.error;
                            return false;
                        }
                        if (created.data.rows.empty())
                        {
                            failure = "SHOW CREATE 没有返回定义：" + name;
                            return false;
                        }
                        const QueryRow& definitionRow = created.data.rows.front();
                        std::size_t best = definitionRow.size();
                        for (std::size_t i = 0; i < definitionRow.size() && i < created.data.table.columns.size();
                             ++i)
                        {
                            const std::string columnName = Lower(created.data.table.columns[i]);
                            if (columnName.find("create") != std::string::npos ||
                                columnName.find("original statement") != std::string::npos)
                            {
                                if (definitionRow[i].has_value())
                                {
                                    best = i;
                                    break;
                                }
                            }
                        }
                        if (best == definitionRow.size())
                        {
                            for (std::size_t i = 0; i < definitionRow.size(); ++i)
                            {
                                if (definitionRow[i].has_value() &&
                                    (best == definitionRow.size() ||
                                     definitionRow[i]->size() > definitionRow[best]->size()))
                                {
                                    best = i;
                                }
                            }
                        }
                        if (best == definitionRow.size() || definitionRow[best]->empty())
                        {
                            failure = "SHOW CREATE 返回的定义为空：" + name;
                            return false;
                        }
                        Detail::SnapshotObject object;
                        object.kind = kind;
                        object.name = name;
                        object.definition = StripDefiner(*definitionRow[best]);
                        objects.push_back(std::move(object));
                    }
                    return true;
                };

                const QueryResult views = connection.Query(
                    "SELECT table_name FROM information_schema.views "
                    "WHERE table_schema = DATABASE() ORDER BY table_name;");
                if (!views.ok)
                {
                    error = views.error;
                    return false;
                }
                if (!addObject(Detail::SnapshotObjectKind::View, views, "SHOW CREATE VIEW", error))
                {
                    return false;
                }

                const QueryResult triggers = connection.Query(
                    "SELECT trigger_name FROM information_schema.triggers "
                    "WHERE trigger_schema = DATABASE() ORDER BY trigger_name;");
                if (!triggers.ok)
                {
                    error = triggers.error;
                    return false;
                }
                if (!addObject(Detail::SnapshotObjectKind::Trigger, triggers, "SHOW CREATE TRIGGER", error))
                {
                    return false;
                }

                const QueryResult routines = connection.Query(
                    "SELECT routine_name, routine_type FROM information_schema.routines "
                    "WHERE routine_schema = DATABASE() ORDER BY routine_type, routine_name;");
                if (!routines.ok)
                {
                    error = routines.error;
                    return false;
                }
                for (const QueryRow& row : routines.data.rows)
                {
                    if (row.size() < 2 || !row[0].has_value() || !row[1].has_value())
                    {
                        continue;
                    }
                    const bool isFunction = Lower(*row[1]) == "function";
                    const QueryResult created = connection.Query(
                        std::string(isFunction ? "SHOW CREATE FUNCTION " : "SHOW CREATE PROCEDURE ") +
                        QuoteIdentifierText(*row[0]) + ";");
                    if (!created.ok || created.data.rows.empty())
                    {
                        error = created.error.empty() ? std::string("SHOW CREATE 没有返回定义") : created.error;
                        return false;
                    }
                    const QueryRow& definitionRow = created.data.rows.front();
                    std::size_t best = definitionRow.size();
                    for (std::size_t i = 0; i < definitionRow.size() && i < created.data.table.columns.size();
                         ++i)
                    {
                        const std::string columnName = Lower(created.data.table.columns[i]);
                        if (columnName.find("create") != std::string::npos && definitionRow[i].has_value())
                        {
                            best = i;
                            break;
                        }
                    }
                    if (best == definitionRow.size())
                    {
                        error = "SHOW CREATE 没有返回例程定义：" + *row[0];
                        return false;
                    }
                    Detail::SnapshotObject object;
                    object.kind = isFunction ? Detail::SnapshotObjectKind::Function
                                             : Detail::SnapshotObjectKind::Procedure;
                    object.name = *row[0];
                    object.definition = StripDefiner(*definitionRow[best]);
                    objects.push_back(std::move(object));
                }

                const QueryResult events = connection.Query(
                    "SELECT event_name FROM information_schema.events "
                    "WHERE event_schema = DATABASE() ORDER BY event_name;");
                if (!events.ok)
                {
                    error = events.error;
                    return false;
                }
                return addObject(Detail::SnapshotObjectKind::Event, events, "SHOW CREATE EVENT", error);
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
                        sql += "HEX(" + identifier + ")";
                    }
                    else if (column.type == DbType::Bit)
                    {
                        if (column.length > 0)
                        {
                            sql += "LPAD(BIN(" + identifier + "), " + std::to_string(column.length) + ", '0')";
                        }
                        else
                        {
                            sql += "BIN(" + identifier + ")";
                        }
                    }
                    else if (column.type == DbType::Boolean)
                    {
                        sql += "CASE WHEN " + identifier + " IS NULL THEN NULL WHEN " + identifier +
                               " <> 0 THEN '1' ELSE '0' END";
                    }
                    else
                    {
                        sql += identifier;
                    }
                }
                sql += " FROM ";
                if (!schema.empty())
                {
                    sql += QuoteIdentifier(schema) + ".";
                }
                sql += QuoteIdentifier(name);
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
                return 64;
            }

            std::string BuildCreateTableSql(const Detail::SnapshotTable& table, const std::string&,
                                            const std::string& targetTable, bool sameEngine,
                                            std::vector<std::string>& warnings) const override
            {
                std::vector<MappedType> mapped;
                mapped.reserve(table.columns.size());
                for (const Detail::SnapshotColumn& column : table.columns)
                {
                    mapped.push_back(MapType(column, sameEngine, warnings));
                }
                const auto columnIndex = [&table](const std::string& name) -> std::size_t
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
                    const std::size_t index = columnIndex(columnName);
                    if (index == table.columns.size() || !mapped[index].indexable)
                    {
                        primaryKeyUsable = false;
                        break;
                    }
                }
                if (!table.primaryKey.empty() && !primaryKeyUsable)
                {
                    warnings.push_back("MySQL 表 " + table.name + " 的主键包含目标无法作为完整索引的列，主键已跳过");
                }

                struct UniquePlan
                {
                    std::string name;
                    std::vector<std::string> columns;
                };
                std::vector<UniquePlan> uniquePlans;
                for (const Detail::SnapshotUniqueKey& key : table.uniqueKeys)
                {
                    bool usable = !key.columns.empty();
                    for (const std::string& columnName : key.columns)
                    {
                        const std::size_t index = columnIndex(columnName);
                        if (index == table.columns.size() || !mapped[index].indexable)
                        {
                            usable = false;
                            break;
                        }
                    }
                    if (!usable)
                    {
                        warnings.push_back("MySQL 表 " + table.name + " 的唯一约束 " + key.name +
                                           " 包含目标无法索引的列，已跳过");
                        continue;
                    }
                    UniquePlan plan;
                    plan.columns = key.columns;
                    std::uint32_t hash = 2166136261u;
                    const std::string seed = targetTable + "\n" + (key.name.empty() ? key.columns.front() : key.name);
                    for (const unsigned char value : seed)
                    {
                        hash ^= value;
                        hash *= 16777619u;
                    }
                    static const char* digits = "0123456789abcdef";
                    std::string hashText(8, '0');
                    for (int i = 7; i >= 0; --i)
                    {
                        hashText[static_cast<std::size_t>(i)] = digits[hash & 0x0fu];
                        hash >>= 4;
                    }
                    plan.name = "dbpool_uq_" + hashText;
                    uniquePlans.push_back(std::move(plan));
                }

                std::vector<bool> autoIncrement(table.columns.size(), false);
                for (std::size_t i = 0; i < table.columns.size(); ++i)
                {
                    if (!table.columns[i].autoIncrement)
                    {
                        continue;
                    }
                    const bool inPrimary = primaryKeyUsable &&
                                           std::find(table.primaryKey.begin(), table.primaryKey.end(),
                                                     table.columns[i].name) != table.primaryKey.end();
                    if (inPrimary)
                    {
                        autoIncrement[i] = true;
                    }
                    else
                    {
                        warnings.push_back("MySQL 表 " + table.name + " 的列 " + table.columns[i].name +
                                           " 自增属性无法在目标主键中保留，已去掉 AUTO_INCREMENT");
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
                    sql += QuoteIdentifier(column.name) + " " + mapped[i].sql;
                    const bool primaryColumn = primaryKeyUsable &&
                                               std::find(table.primaryKey.begin(), table.primaryKey.end(),
                                                         column.name) != table.primaryKey.end();
                    if (!column.nullable || primaryColumn)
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
                                warnings.push_back("MySQL 表 " + table.name + " 的列 " + column.name +
                                                   " 默认值表达式无法跨引擎映射，目标未设置默认值");
                            }
                        }
                    }
                    if (autoIncrement[i])
                    {
                        sql += " AUTO_INCREMENT";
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
                for (const UniquePlan& plan : uniquePlans)
                {
                    sql += ", UNIQUE KEY " + QuoteIdentifier(plan.name) + " (";
                    for (std::size_t i = 0; i < plan.columns.size(); ++i)
                    {
                        if (i > 0)
                        {
                            sql += ", ";
                        }
                        sql += QuoteIdentifier(plan.columns[i]);
                    }
                    sql += ")";
                }
                sql += ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;";
                return sql;
            }

            std::string BuildCreateIndexSql(const Detail::SnapshotTable& table,
                                            const Detail::SnapshotIndex& index, const std::string&,
                                            const std::string& targetTable, std::size_t ordinal,
                                            bool sameEngine,
                                            std::vector<std::string>& warnings) const override
            {
                // 以同引擎模式映射列类型，用来判断是否可作为 MySQL 完整索引。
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
                                warnings.push_back("MySQL 表 " + table.name + " 的索引 " + index.name +
                                                   " 包含目标无法索引的列 " + columnName + "，已跳过");
                                return {};
                            }
                            break;
                        }
                    }
                    if (!found)
                    {
                        warnings.push_back("MySQL 表 " + table.name + " 的索引 " + index.name +
                                           " 引用了不存在的列 " + columnName + "，已跳过");
                        return {};
                    }
                }
                std::string sql = index.unique ? "CREATE UNIQUE INDEX " : "CREATE INDEX ";
                sql += QuoteIdentifier("dbpool_ix_" + std::to_string(ordinal)) + " ON " +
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
                output = "CONVERT(X'" + HexEncode(*value) + "' USING utf8mb4)";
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
                    error = "目标连接配置不是 MySQL::Config";
                    return Detail::SnapshotCreateResult::Failed;
                }
                if (!IsSnapshotName(name))
                {
                    error = "MySQL 快照数据库名称非法";
                    return Detail::SnapshotCreateResult::Failed;
                }
                Config adminConfig = *config;
                adminConfig.database.clear();
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 MySQL 目标服务器失败";
                    return Detail::SnapshotCreateResult::Failed;
                }
                const QueryResult exists = admin->Query(
                    "SELECT schema_name FROM information_schema.schemata WHERE schema_name = " +
                    QuoteString(name) + ";");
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
                                         " CHARACTER SET utf8mb4;", error))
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
                    error = "连接新建 MySQL 快照数据库失败：" + name;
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
                    error = "目标连接配置不是 MySQL::Config";
                    return false;
                }
                Config adminConfig = *config;
                adminConfig.database.clear();
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 MySQL 目标服务器失败";
                    return false;
                }
                const QueryResult result =
                    admin->Query("SELECT schema_name FROM information_schema.schemata ORDER BY schema_name;");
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
                    error = "目标连接配置不是 MySQL::Config";
                    return false;
                }
                if (!IsSnapshotName(name))
                {
                    error = "MySQL 快照数据库名称非法";
                    return false;
                }
                Config adminConfig = *config;
                adminConfig.database.clear();
                std::shared_ptr<Connection> admin = std::make_shared<Connection>(false);
                if (!admin->Connect(adminConfig))
                {
                    error = "连接 MySQL 目标服务器失败";
                    return false;
                }
                return Execute(*admin, "DROP DATABASE IF EXISTS " + QuoteIdentifierText(name) + ";", error);
            }

        };
    } // namespace

    std::shared_ptr<Detail::DbPoolSnapshotDriver> CreateSnapshotDriver()
    {
        return std::make_shared<MySQLSnapshotDriver>();
    }
} // namespace Sql::MySQL
