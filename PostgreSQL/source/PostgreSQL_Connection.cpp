/// @file        PostgreSQL/source/PostgreSQL_Connection.cpp
/// @brief       PostgreSQL 后端实现：基于 libpq 的连接、Ping、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "PostgreSQL_Connection.h"

#include <optional>
#include <utility>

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

        /// @brief 将 PostgreSQL 内置类型 OID 转换为可读的数据格式名
        std::string PostgreSQLTypeName(Oid oid)
        {
            switch (oid)
            {
            case 16:
                return "BOOLEAN";
            case 17:
                return "BYTEA";
            case 18:
                return "CHAR";
            case 19:
                return "NAME";
            case 20:
                return "BIGINT";
            case 21:
                return "SMALLINT";
            case 23:
                return "INTEGER";
            case 25:
                return "TEXT";
            case 26:
                return "OID";
            case 114:
                return "JSON";
            case 142:
                return "XML";
            case 700:
                return "REAL";
            case 701:
                return "DOUBLE PRECISION";
            case 1042:
                return "CHAR";
            case 1043:
                return "VARCHAR";
            case 1082:
                return "DATE";
            case 1083:
                return "TIME";
            case 1114:
                return "TIMESTAMP";
            case 1184:
                return "TIMESTAMP WITH TIME ZONE";
            case 1186:
                return "INTERVAL";
            case 1266:
                return "TIME WITH TIME ZONE";
            case 1560:
                return "BIT";
            case 1562:
                return "BIT VARYING";
            case 1700:
                return "NUMERIC";
            case 2950:
                return "UUID";
            case 3802:
                return "JSONB";
            case 4072:
                return "JSONPATH";
            default:
                return "OID:" + std::to_string(static_cast<unsigned int>(oid));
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

    PGresult* Connection::QueryReturn(const std::string& sql)
    {
        if (conn == nullptr || !Connecting)
        {
            Utils::Out::Release::outErr("PostgreSQL 数据库未连接");
            return nullptr;
        }

        PGresult* result = PQexec(conn, sql.c_str());
        if (result == nullptr)
        {
            Utils::Out::Release::outErr("PostgreSQL 查询失败：" + ErrorText(result, conn));
            return nullptr;
        }

        const ExecStatusType status = PQresultStatus(result);
        if (status != PGRES_TUPLES_OK)
        {
            if (status != PGRES_COMMAND_OK)
            {
                Utils::Out::Release::outErr("PostgreSQL 查询失败：" + ErrorText(result, conn));
            }
            PQclear(result);
            return nullptr;
        }

        SetUpdateLastTime();
        return result;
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
            result.error = "PostgreSQL 数据库未连接";
            Utils::Out::Release::outErr(result.error);
            return result;
        }

        PGresult* native = PQexec(conn, sql.c_str());
        if (native == nullptr)
        {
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
            return result;
        }

        if (status != PGRES_TUPLES_OK)
        {
            result.error = ErrorText(native, conn);
            Utils::Out::Release::outErr("PostgreSQL 查询失败：" + result.error);
            PQclear(native);
            return result;
        }

        const int columns = PQnfields(native);
        result.columns.reserve(static_cast<size_t>(columns));
        result.formats.reserve(static_cast<size_t>(columns));
        for (int i = 0; i < columns; ++i)
        {
            const char* name = PQfname(native, i);
            result.columns.emplace_back(name != nullptr ? name : "");
            result.formats.emplace_back(PostgreSQLTypeName(PQftype(native, i)));
        }

        const int rows = PQntuples(native);
        result.table.reserve(static_cast<size_t>(rows));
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
            result.table.push_back(std::move(values));
        }

        const char* commandStatus = PQcmdStatus(native);
        if (commandStatus != nullptr)
        {
            result.info = commandStatus;
        }

        PQclear(native);
        SetUpdateLastTime();
        result.ok = true;
        return result;
    }

} // namespace Sql::PostgreSQL
