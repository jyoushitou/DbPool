/// @file        PostgreSQL/source/PostgreSQL_Connection.cpp
/// @brief       PostgreSQL 后端实现：基于 libpq 的连接、Ping、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "PostgreSQL_Connection.h"

#include <cstring>
#include <optional>
#include <utility>
#include <vector>

namespace Sql::PostgreSQL
{
    namespace
    {
        /// @brief 取 libpq 结果或连接上的错误文本
        std::string ErrorText(PGresult* result, PGconn* connection)
        {
            const char* message = result != nullptr ? PQresultErrorMessage(result) : nullptr;
            if (message == nullptr || message[0] == '\0')
            {
                message = connection != nullptr ? PQerrorMessage(connection) : nullptr;
            }
            return message != nullptr ? std::string(message) : std::string();
        }

        /// @brief 是否为 SQL 空白字符
        bool IsTokenWhitespace(char c)
        {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
        }

        /// @brief 不区分大小写比较完整 token
        bool EqualsIgnoreCaseToken(const std::string& value, const char* expected)
        {
            const std::size_t length = std::strlen(expected);
            if (value.size() != length)
            {
                return false;
            }
            for (std::size_t i = 0; i < length; ++i)
            {
                char c = value[i];
                if (c >= 'A' && c <= 'Z')
                {
                    c = static_cast<char>(c - 'A' + 'a');
                }
                if (c != expected[i])
                {
                    return false;
                }
            }
            return true;
        }

        /// @brief 按空白拆分 SQL 片段
        void SplitTokens(const std::string& text, std::vector<std::string>& tokens)
        {
            tokens.clear();
            std::size_t index = 0;
            while (index < text.size())
            {
                while (index < text.size() && IsTokenWhitespace(text[index]))
                {
                    ++index;
                }
                if (index >= text.size())
                {
                    break;
                }
                const std::size_t begin = index;
                while (index < text.size() && !IsTokenWhitespace(text[index]))
                {
                    ++index;
                }
                tokens.emplace_back(text, begin, index - begin);
            }
        }

        /// @brief 将 PostgreSQL 内置类型 OID 映射为通用数据类型枚举
        DbType PostgreSQLTypeName(Oid oid)
        {
            switch (oid)
            {
            case 16:
                return DbType::Boolean;
            case 17:
                return DbType::Binary;
            case 18:
                return DbType::String;
            case 19:
                return DbType::String;
            case 20:
                return DbType::Int64;
            case 21:
                return DbType::Int16;
            case 23:
                return DbType::Int32;
            case 25:
                return DbType::String;
            case 26:
                return DbType::Other;
            case 114:
                return DbType::Json;
            case 142:
                return DbType::Other;
            case 700:
                return DbType::Float;
            case 701:
                return DbType::Double;
            case 705:
                return DbType::Unknown;
            case 790:
                return DbType::Decimal;
            case 1042:
                return DbType::String;
            case 1043:
                return DbType::String;
            case 1082:
                return DbType::Date;
            case 1083:
                return DbType::Time;
            case 1114:
                return DbType::DateTime;
            case 1184:
                return DbType::DateTime;
            case 1186:
                return DbType::Other;
            case 1266:
                return DbType::Time;
            case 1560:
                return DbType::Bit;
            case 1562:
                return DbType::Bit;
            case 1700:
                return DbType::Decimal;
            case 2950:
                return DbType::Uuid;
            case 3802:
                return DbType::Json;
            case 4072:
                return DbType::Json;
            default:
                return DbType::Other;
            }
        }
    } // namespace

    Connection::Connection(bool TempConnect) : Sql::Connection(TempConnect)
    {
    }

    Connection::~Connection()
    {
        DisConnect();
    }

    bool Connection::Connect(const Config& config)
    {
        DisConnect();

        const std::string port = std::to_string(config.port);
        const std::string connectTimeout = std::to_string(config.connectTimeoutSeconds);

        const char* keywords[] = {
            "host", "port", "user", "password", "dbname", "connect_timeout", "sslmode", "application_name", nullptr};
        const char* values[] = {config.host.c_str(),
                                port.c_str(),
                                config.user.c_str(),
                                config.password.c_str(),
                                config.database.c_str(),
                                connectTimeout.c_str(),
                                config.sslMode.c_str(),
                                config.applicationName.c_str(),
                                nullptr};

        conn = PQconnectdbParams(keywords, values, 0);
        if (conn == nullptr || PQstatus(conn) != CONNECTION_OK)
        {
            Utils::Out::Release::outErr("PostgreSQL 连接失败：" + ErrorText(nullptr, conn));
            if (conn != nullptr)
            {
                PQfinish(conn);
                conn = nullptr;
            }
            Connecting = false;
            return false;
        }

        Connecting = true;
        SetUpdateLastTime();
        RefreshTableStructures();
        return true;
    }

    void Connection::DisConnect()
    {
        if (conn != nullptr)
        {
            PQfinish(conn);
            conn = nullptr;
        }
        Connecting = false;
        tableStructures.clear();
    }

    void Connection::Close() noexcept
    {
        try
        {
            DisConnect();
        }
        catch (...)
        {
        }
    }

    bool Connection::Ping()
    {
        if (conn == nullptr || !Connecting)
        {
            return false;
        }

        PGresult* result = PQexec(conn, "SELECT 1;");
        const bool ok = result != nullptr && PQresultStatus(result) == PGRES_TUPLES_OK;
        if (!ok)
        {
            Utils::Out::Release::outErr("PostgreSQL Ping 失败：" + ErrorText(result, conn));
            Connecting = false;
        }
        if (result != nullptr)
        {
            PQclear(result);
        }
        if (ok)
        {
            SetUpdateLastTime();
        }
        return ok;
    }

    bool Connection::QueryNoReturn(const std::string& sql)
    {
        if (conn == nullptr || !Connecting)
        {
            Utils::Out::Release::outErr("PostgreSQL 数据库未连接，请先连接");
            return false;
        }

        PGresult* result = PQexec(conn, sql.c_str());
        if (result == nullptr)
        {
            Utils::Out::Release::outErr("PostgreSQL 执行失败：" + ErrorText(result, conn));
            return false;
        }

        const ExecStatusType status = PQresultStatus(result);
        if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK)
        {
            Utils::Out::Release::outErr("PostgreSQL 执行失败：" + ErrorText(result, conn));
            PQclear(result);
            return false;
        }

        PQclear(result);
        SetUpdateLastTime();
        return true;
    }

    bool Connection::QuoteValue(const DbValue& value, std::string& out) const
    {
        if (!value.has_value())
        {
            out = "NULL";
            return true;
        }
        if (!Connecting || conn == nullptr)
        {
            return false;
        }

        char* escaped = PQescapeLiteral(conn, value->data(), value->size());
        if (escaped == nullptr)
        {
            return false;
        }
        out = escaped;
        PQfreemem(escaped);
        return true;
    }

    QueryResult Connection::QueryImpl(const std::string& sql)
    {
        QueryResult result;

        if (conn == nullptr || !Connecting)
        {
            result.status = QueryStatus::NotConnected;
            result.error = "PostgreSQL 数据库未连接";
            Utils::Out::Release::outErr(result.error);
            return result;
        }

        PGresult* native = PQexec(conn, sql.c_str());
        if (native == nullptr)
        {
            result.status = QueryStatus::Failed;
            result.error = ErrorText(native, conn);
            Utils::Out::Release::outErr("PostgreSQL 查询失败：" + result.error);
            return result;
        }

        const ExecStatusType status = PQresultStatus(native);
        if (status == PGRES_COMMAND_OK)
        {
            const char* commandStatus = PQcmdStatus(native);
            if (commandStatus != nullptr)
            {
                result.info = commandStatus;
            }
            PQclear(native);
            SetUpdateLastTime();
            result.ok = true;
            result.status = QueryStatus::Success;
            return result;
        }

        if (status != PGRES_TUPLES_OK)
        {
            result.status = QueryStatus::Failed;
            result.error = ErrorText(native, conn);
            Utils::Out::Release::outErr("PostgreSQL 查询失败：" + result.error);
            PQclear(native);
            return result;
        }

        const int columns = PQnfields(native);
        result.data.table.columns.reserve(static_cast<size_t>(columns));
        result.data.table.formats.reserve(static_cast<size_t>(columns));
        result.data.table.constraints.reserve(static_cast<size_t>(columns));
        for (int i = 0; i < columns; ++i)
        {
            const char* name = PQfname(native, i);
            result.data.table.columns.emplace_back(name != nullptr ? name : "");
            result.data.table.formats.emplace_back(PostgreSQLTypeName(PQftype(native, i)));
            result.data.table.constraints.emplace_back();
        }

        const int rows = PQntuples(native);
        result.data.rows.reserve(static_cast<size_t>(rows));
        for (int row = 0; row < rows; ++row)
        {
            QueryRow values;
            values.reserve(static_cast<size_t>(columns));
            for (int column = 0; column < columns; ++column)
            {
                if (PQgetisnull(native, row, column))
                {
                    values.emplace_back(std::nullopt);
                }
                else
                {
                    values.emplace_back(
                        std::string(PQgetvalue(native, row, column), static_cast<size_t>(PQgetlength(native, row, column))));
                }
            }
            result.data.rows.push_back(std::move(values));
        }

        const char* commandStatus = PQcmdStatus(native);
        if (commandStatus != nullptr)
        {
            result.info = commandStatus;
        }

        PQclear(native);
        SetUpdateLastTime();
        result.ok = true;
        result.status = QueryStatus::Success;
        return result;
    }

    /// @brief 查询当前数据库中的所有表名
    bool Connection::QueryTableNames(std::vector<std::string>& names)
    {
        names.clear();
        QueryResult result = QueryImpl(
            "select table_schema || '.' || table_name from information_schema.tables "
            "where table_type = 'BASE TABLE' and table_schema not in ('pg_catalog', 'information_schema') "
            "and table_schema not like 'pg_toast%' order by table_schema, table_name;");
        if (!result.ok)
        {
            return false;
        }

        names.reserve(result.data.rows.size());
        for (const QueryRow& row : result.data.rows)
        {
            if (!row.empty() && row[0].has_value() && !row[0]->empty())
            {
                names.push_back(*row[0]);
            }
        }
        return true;
    }

    bool Connection::ValidateSchemaName(const std::string& schema)
    {
        return schema.find('.') == std::string::npos && ValidateIdentifier(schema);
    }

    bool Connection::ValidateSchemaOptions(const std::string& options)
    {
        if (!ValidateDDLFragment(options, true))
        {
            return false;
        }

        std::vector<std::string> tokens;
        SplitTokens(options, tokens);
        if (tokens.empty())
        {
            return true;
        }
        return tokens.size() == 2 && EqualsIgnoreCaseToken(tokens[0], "authorization") &&
               ValidateSchemaName(tokens[1]);
    }

    bool Connection::ValidateSchemaAction(const std::string& action)
    {
        if (!ValidateDDLFragment(action))
        {
            return false;
        }

        std::vector<std::string> tokens;
        SplitTokens(action, tokens);
        if (tokens.size() != 3 || !EqualsIgnoreCaseToken(tokens[1], "to"))
        {
            return false;
        }
        if (!EqualsIgnoreCaseToken(tokens[0], "rename") && !EqualsIgnoreCaseToken(tokens[0], "owner"))
        {
            return false;
        }
        return ValidateSchemaName(tokens[2]);
    }

    /// @brief      创建表并追加 PostgreSQL 表级选项
    DbResult Connection::Create(const std::string& table, const std::string& definition,
                                const std::string& tableOptions)
    {
        if (!ValidateIdentifier(table) || !ValidateDDLFragment(definition) ||
            !ValidateDDLFragment(tableOptions, true))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(24 + table.size() + definition.size() + tableOptions.size());
        sql += "create table ";
        sql += table;
        sql += " (";
        sql += definition;
        sql += ")";
        if (!tableOptions.empty())
        {
            sql += " ";
            sql += tableOptions;
        }
        sql += ";";
        return ExecuteDDL(sql);
    }

    /// @brief      使用 SELECT 结果创建表（CREATE TABLE ... AS SELECT）
    DbResult Connection::CreateAs(const std::string& table, const std::string& selectSql,
                                  const std::string& tableOptions)
    {
        if (!ValidateIdentifier(table) || !ValidateSelectSql(selectSql) ||
            !ValidateDDLFragment(tableOptions, true))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(32 + table.size() + selectSql.size() + tableOptions.size());
        sql += "create table ";
        sql += table;
        if (!tableOptions.empty())
        {
            sql += " ";
            sql += tableOptions;
        }
        sql += " as ";
        sql += selectSql;
        sql += ";";
        return ExecuteDDL(sql);
    }

    /// @brief      创建 PostgreSQL schema
    DbResult Connection::CreateSchema(const std::string& schema, const std::string& options)
    {
        if (!ValidateSchemaName(schema) || !ValidateSchemaOptions(options))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(16 + schema.size() + options.size());
        sql += "create schema ";
        sql += schema;
        if (!options.empty())
        {
            sql += " ";
            sql += options;
        }
        sql += ";";
        return ExecuteDDL(sql);
    }

    /// @brief      修改 PostgreSQL schema
    DbResult Connection::AlterSchema(const std::string& schema, const std::string& action)
    {
        if (!ValidateSchemaName(schema) || !ValidateSchemaAction(action))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(16 + schema.size() + action.size());
        sql += "alter schema ";
        sql += schema;
        sql += " ";
        sql += action;
        sql += ";";
        return ExecuteDDL(sql);
    }

    /// @brief      删除 PostgreSQL schema
    DbResult Connection::DropSchema(const std::string& schema, bool cascade)
    {
        if (!ValidateSchemaName(schema))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(14 + schema.size());
        sql += "drop schema ";
        sql += schema;
        if (cascade)
        {
            sql += " cascade";
        }
        sql += ";";
        return ExecuteDDL(sql);
    }

} // namespace Sql::PostgreSQL
