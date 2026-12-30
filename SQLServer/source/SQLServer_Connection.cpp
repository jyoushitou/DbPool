/// @file        SQLServer/source/SQLServer_Connection.cpp
/// @brief       SQL Server 后端实现：基于 ODBC C API 的连接、Ping、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "SQLServer_Connection.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace Sql::SQLServer
{
    namespace
    {
#ifdef _WIN32
        /// @brief ODBC Driver 18 的共享内存连接在 Windows 下使用 Unicode 连接串更稳定
        std::wstring ToWide(const std::string& text)
        {
            if (text.empty())
            {
                return std::wstring();
            }
            const int length =
                MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            if (length <= 0)
            {
                return std::wstring();
            }
            std::wstring wide(static_cast<size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
            return wide;
        }
#endif

        /// @brief 将 UTF-8 转换为 ODBC UTF-16 宽字符并追加结束符
        bool Utf8ToOdbcWide(const std::string& input, std::vector<SQLWCHAR>& output)
        {
            static_assert(sizeof(SQLWCHAR) == 2, "ODBC SQLWCHAR must be 16-bit");
            output.clear();
            const auto append = [&output](std::uint16_t unit)
            { output.push_back(static_cast<SQLWCHAR>(unit)); };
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
                    append(static_cast<std::uint16_t>(codePoint));
                }
                else
                {
                    codePoint -= 0x10000;
                    append(static_cast<std::uint16_t>(0xD800 + (codePoint >> 10)));
                    append(static_cast<std::uint16_t>(0xDC00 + (codePoint & 0x3FF)));
                }
                i += extra + 1;
            }
            append(0);
            return true;
        }

        /// @brief 将 ODBC UTF-16 宽字符转换为 UTF-8；units 为不含结束符的字符数
        bool OdbcWideToUtf8(const SQLWCHAR* input, std::size_t units, std::string& output)
        {
            output.clear();
            std::size_t i = 0;
            while (i < units)
            {
                std::uint32_t codePoint = static_cast<std::uint16_t>(input[i++]);
                if (codePoint >= 0xD800 && codePoint <= 0xDBFF)
                {
                    if (i >= units)
                    {
                        return false;
                    }
                    const std::uint32_t low = static_cast<std::uint16_t>(input[i++]);
                    if (low < 0xDC00 || low > 0xDFFF)
                    {
                        return false;
                    }
                    codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
                }
                else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF)
                {
                    return false;
                }
                if (codePoint < 0x80)
                {
                    output.push_back(static_cast<char>(codePoint));
                }
                else if (codePoint < 0x800)
                {
                    output.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
                    output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
                }
                else if (codePoint < 0x10000)
                {
                    output.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
                    output.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
                    output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
                }
                else
                {
                    output.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
                    output.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
                    output.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
                    output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
                }
            }
            return true;
        }

        /// @brief 读取 ODBC 诊断记录，合并成一条错误文本
        std::string DiagText(SQLSMALLINT handleType, SQLHANDLE handle)
        {
            std::string message;
            SQLSMALLINT record = 1;

            while (record <= 16)
            {
                SQLCHAR state[6] = {};
                SQLCHAR text[1024] = {};
                SQLINTEGER nativeError = 0;
                SQLSMALLINT textLength = 0;

                const SQLRETURN rc =
                    SQLGetDiagRec(handleType, handle, record, state, &nativeError, text, sizeof(text), &textLength);
                if (rc == SQL_NO_DATA)
                {
                    break;
                }
                if (!SQL_SUCCEEDED(rc))
                {
                    break;
                }

                if (!message.empty())
                {
                    message += " | ";
                }
                message.append(reinterpret_cast<const char*>(state));
                message += ": ";
                message.append(reinterpret_cast<const char*>(text),
                               textLength > 0 ? static_cast<size_t>(textLength) : 0);
                ++record;
            }

            return message.empty() ? std::string("未知 ODBC 错误") : message;
        }

        /// @brief 将 ODBC SQL 类型码映射为通用数据类型枚举
        DbType SqlServerTypeName(SQLSMALLINT type)
        {
            switch (type)
            {
            case SQL_CHAR:
            case SQL_WCHAR:
                return DbType::String;
            case SQL_VARCHAR:
            case SQL_WVARCHAR:
                return DbType::String;
            case SQL_LONGVARCHAR:
            case SQL_WLONGVARCHAR:
                return DbType::String;
            case SQL_DECIMAL:
            case SQL_NUMERIC:
                return DbType::Decimal;
            case SQL_SMALLINT:
                return DbType::Int16;
            case SQL_INTEGER:
                return DbType::Int32;
            case SQL_REAL:
                return DbType::Float;
            case SQL_FLOAT:
            case SQL_DOUBLE:
                return DbType::Double;
            case SQL_BIT:
                return DbType::Bit;
            case SQL_TINYINT:
                return DbType::Int8;
            case SQL_BIGINT:
                return DbType::Int64;
            case SQL_BINARY:
            case SQL_VARBINARY:
            case SQL_LONGVARBINARY:
                return DbType::Binary;
            case SQL_DATE:
            case SQL_TYPE_DATE:
                return DbType::Date;
            case SQL_TIME:
            case SQL_TYPE_TIME:
                return DbType::Time;
            case SQL_TIMESTAMP:
            case SQL_TYPE_TIMESTAMP:
                return DbType::DateTime;
            case SQL_GUID:
                return DbType::Uuid;
            default:
                return DbType::Other;
            }
        }

        /// @brief 转义 ODBC 连接字符串中的大括号值
        std::string EscapeBraces(const std::string& value)
        {
            std::string output;
            output.reserve(value.size());
            for (char c : value)
            {
                if (c == '}')
                {
                    output += "}}";
                }
                else
                {
                    output += c;
                }
            }
            return output;
        }

        /// @brief 必要时用 {} 包住 ODBC 连接字符串的值
        std::string QuoteValue(const std::string& value)
        {
            bool needBraces = value.empty();
            if (!needBraces && (!value.empty() && (value.front() == ' ' || value.back() == ' ')))
            {
                needBraces = true;
            }

            for (char c : value)
            {
                if (c == ';' || c == '{' || c == '}' || c == '=')
                {
                    needBraces = true;
                    break;
                }
            }

            if (!needBraces)
            {
                return value;
            }
            return "{" + EscapeBraces(value) + "}";
        }

        /// @brief 由零散参数拼出 Driver=... 的 ODBC 连接字符串
        std::string BuildConnectionString(const Config& config)
        {
            if (!config.connectionString.empty())
            {
                return config.connectionString;
            }

            std::string server = config.host;
            if (config.port != 0)
            {
                server += "," + std::to_string(config.port);
            }

            std::string text = "Driver={" + EscapeBraces(config.driver) + "};";
            text += "Server=" + QuoteValue(server) + ";";
            if (!config.database.empty())
            {
                text += "Database=" + QuoteValue(config.database) + ";";
            }

            if (config.trustedConnection)
            {
                text += "Trusted_Connection=yes;";
            }
            else
            {
                text += "Uid=" + QuoteValue(config.user) + ";";
                text += "Pwd=" + QuoteValue(config.password) + ";";
            }

            text += std::string("Encrypt=") + (config.encrypt ? "yes;" : "no;");
            if (config.trustServerCertificate)
            {
                text += "TrustServerCertificate=yes;";
            }
            text += "APP=dbpool;";
            return text;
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

        SQLHENV newEnv = SQL_NULL_HENV;
        SQLHDBC newDbc = SQL_NULL_HDBC;

        SQLRETURN rc = SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &newEnv);
        if (!SQL_SUCCEEDED(rc))
        {
            Utils::Out::Release::outErr("SQL Server 连接失败：无法分配 ODBC 环境句柄");
            return false;
        }

        SQLSetEnvAttr(newEnv, SQL_ATTR_ODBC_VERSION, reinterpret_cast<SQLPOINTER>(SQL_OV_ODBC3), 0);

        rc = SQLAllocHandle(SQL_HANDLE_DBC, newEnv, &newDbc);
        if (!SQL_SUCCEEDED(rc))
        {
            Utils::Out::Release::outErr("SQL Server 连接失败：" + DiagText(SQL_HANDLE_ENV, newEnv));
            SQLFreeHandle(SQL_HANDLE_ENV, newEnv);
            return false;
        }

        if (config.connectTimeoutSeconds > 0)
        {
            SQLSetConnectAttr(newDbc, SQL_ATTR_LOGIN_TIMEOUT,
                              reinterpret_cast<SQLPOINTER>(static_cast<uintptr_t>(config.connectTimeoutSeconds)), 0);
        }

        const std::string connectionString = BuildConnectionString(config);
        SQLSMALLINT outputLength = 0;

#ifdef _WIN32
        std::wstring wideConnectionString = ToWide(connectionString);
        SQLWCHAR outputString[1024] = {};
        rc = SQLDriverConnectW(newDbc, nullptr, wideConnectionString.data(), SQL_NTS, outputString,
                               static_cast<SQLSMALLINT>(sizeof(outputString) / sizeof(outputString[0])),
                               &outputLength, SQL_DRIVER_NOPROMPT);
#else
        SQLCHAR outputString[1024] = {};
        rc = SQLDriverConnect(newDbc, nullptr, reinterpret_cast<SQLCHAR*>(const_cast<char*>(connectionString.c_str())),
                              SQL_NTS, outputString, static_cast<SQLSMALLINT>(sizeof(outputString)), &outputLength,
                              SQL_DRIVER_NOPROMPT);
#endif
        if (!SQL_SUCCEEDED(rc))
        {
            Utils::Out::Release::outErr("SQL Server 连接失败：" + DiagText(SQL_HANDLE_DBC, newDbc));
            SQLFreeHandle(SQL_HANDLE_DBC, newDbc);
            SQLFreeHandle(SQL_HANDLE_ENV, newEnv);
            return false;
        }

        env = newEnv;
        dbc = newDbc;
        Connecting = true;
        SetUpdateLastTime();
        RefreshTableStructures();
        return true;
    }

    void Connection::DisConnect()
    {
        if (dbc != SQL_NULL_HDBC)
        {
            SQLDisconnect(dbc);
            SQLFreeHandle(SQL_HANDLE_DBC, dbc);
            dbc = SQL_NULL_HDBC;
        }
        if (env != SQL_NULL_HENV)
        {
            SQLFreeHandle(SQL_HANDLE_ENV, env);
            env = SQL_NULL_HENV;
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
        if (!Connecting || dbc == SQL_NULL_HDBC)
        {
            return false;
        }

        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLRETURN rc = SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        if (!SQL_SUCCEEDED(rc))
        {
            Utils::Out::Release::outErr("SQL Server Ping 失败：" + DiagText(SQL_HANDLE_DBC, dbc));
            Connecting = false;
            return false;
        }

        rc = SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>("SELECT 1;")), SQL_NTS);
        const bool ok = SQL_SUCCEEDED(rc);
        if (!ok)
        {
            Utils::Out::Release::outErr("SQL Server Ping 失败：" + DiagText(SQL_HANDLE_STMT, stmt));
            Connecting = false;
        }

        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        if (ok)
        {
            SetUpdateLastTime();
        }
        return ok;
    }

bool Connection::QueryNoReturnImpl(const std::string& sql)
    {
        if (!Connecting || dbc == SQL_NULL_HDBC)
        {
            Utils::Out::Release::outErr("SQL Server 数据库未连接，请先连接");
            return false;
        }

        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLRETURN rc = SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        if (!SQL_SUCCEEDED(rc))
        {
            Utils::Out::Release::outErr("SQL Server 分配语句句柄失败：" + DiagText(SQL_HANDLE_DBC, dbc));
            return false;
        }

        std::vector<SQLWCHAR> wideSql;
        if (!Utf8ToOdbcWide(sql, wideSql))
        {
            Utils::Out::Release::outErr("SQL Server 执行失败：SQL 不是有效的 UTF-8");
            SQLFreeHandle(SQL_HANDLE_STMT, stmt);
            return false;
        }
        rc = SQLExecDirectW(stmt, wideSql.data(), SQL_NTS);
        if (!SQL_SUCCEEDED(rc))
        {
            Utils::Out::Release::outErr("SQL Server 执行失败：" + DiagText(SQL_HANDLE_STMT, stmt));
            SQLFreeHandle(SQL_HANDLE_STMT, stmt);
            return false;
        }

        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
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

        out = "'";
        out.reserve(value->size() + 2);
        for (char c : *value)
        {
            if (c == '\'')
            {
                out += "''";
            }
            else
            {
                out += c;
            }
        }
        out += "'";
        return true;
    }

    QueryResult Connection::QueryImpl(const std::string& sql)
    {
        QueryResult result;

        if (!Connecting || dbc == SQL_NULL_HDBC)
        {
            result.status = QueryStatus::NotConnected;
            result.error = "SQL Server 数据库未连接";
            Utils::Out::Release::outErr(result.error);
            return result;
        }

        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLRETURN rc = SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        if (!SQL_SUCCEEDED(rc))
        {
            result.status = QueryStatus::Failed;
            result.error = DiagText(SQL_HANDLE_DBC, dbc);
            Utils::Out::Release::outErr("SQL Server 分配语句句柄失败：" + result.error);
            return result;
        }

        std::vector<SQLWCHAR> wideSql;
        if (!Utf8ToOdbcWide(sql, wideSql))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "SQL 不是有效的 UTF-8";
            Utils::Out::Release::outErr("SQL Server 查询失败：" + result.error);
            SQLFreeHandle(SQL_HANDLE_STMT, stmt);
            return result;
        }
        rc = SQLExecDirectW(stmt, wideSql.data(), SQL_NTS);
        if (!SQL_SUCCEEDED(rc))
        {
            result.status = QueryStatus::Failed;
            result.error = DiagText(SQL_HANDLE_STMT, stmt);
            Utils::Out::Release::outErr("SQL Server 查询失败：" + result.error);
            SQLFreeHandle(SQL_HANDLE_STMT, stmt);
            return result;
        }

        SQLSMALLINT columnCount = 0;
        rc = SQLNumResultCols(stmt, &columnCount);
        if (!SQL_SUCCEEDED(rc))
        {
            result.status = QueryStatus::Failed;
            result.error = DiagText(SQL_HANDLE_STMT, stmt);
            Utils::Out::Release::outErr("SQL Server 获取列数失败：" + result.error);
            SQLFreeHandle(SQL_HANDLE_STMT, stmt);
            return result;
        }

        // 没有结果集的语句（INSERT / UPDATE / DDL 等）也算执行成功
        if (columnCount <= 0)
        {
            SQLFreeHandle(SQL_HANDLE_STMT, stmt);
            SetUpdateLastTime();
            result.ok = true;
            result.status = QueryStatus::Success;
            return result;
        }

        result.data.table.columns.reserve(static_cast<size_t>(columnCount));
        result.data.table.formats.reserve(static_cast<size_t>(columnCount));
        result.data.table.constraints.reserve(static_cast<size_t>(columnCount));
        for (SQLSMALLINT i = 1; i <= columnCount; ++i)
        {
            SQLWCHAR name[512] = {};
            SQLSMALLINT nameLength = 0;
            SQLSMALLINT dataType = 0;
            SQLSMALLINT decimalDigits = 0;
            SQLSMALLINT nullable = 0;
            SQLULEN columnSize = 0;

            rc = SQLDescribeColW(stmt, static_cast<SQLUSMALLINT>(i), name,
                                 static_cast<SQLSMALLINT>(sizeof(name) / sizeof(SQLWCHAR)), &nameLength,
                                 &dataType, &columnSize, &decimalDigits, &nullable);
            if (!SQL_SUCCEEDED(rc))
            {
                result.status = QueryStatus::Failed;
                result.error = DiagText(SQL_HANDLE_STMT, stmt);
                Utils::Out::Release::outErr("SQL Server 获取列名失败：" + result.error);
                SQLFreeHandle(SQL_HANDLE_STMT, stmt);
                return result;
            }

            std::string columnName;
            if (!OdbcWideToUtf8(name, nameLength > 0 ? static_cast<std::size_t>(nameLength) : 0, columnName))
            {
                result.status = QueryStatus::Failed;
                result.error = "列名不是有效的 UTF-16";
                Utils::Out::Release::outErr("SQL Server 获取列名失败：" + result.error);
                SQLFreeHandle(SQL_HANDLE_STMT, stmt);
                return result;
            }
            result.data.table.columns.emplace_back(std::move(columnName));
            result.data.table.formats.emplace_back(SqlServerTypeName(dataType));

            QueryColumnConstraint constraint;
            constraint.nullable = nullable != SQL_NO_NULLS;
            constraint.maxLength = static_cast<std::size_t>(columnSize);
            constraint.decimals = static_cast<unsigned int>(decimalDigits);
            result.data.table.constraints.push_back(std::move(constraint));
        }

        while (true)
        {
            rc = SQLFetch(stmt);
            if (rc == SQL_NO_DATA)
            {
                break;
            }
            if (!SQL_SUCCEEDED(rc))
            {
                result.status = QueryStatus::Failed;
                result.error = DiagText(SQL_HANDLE_STMT, stmt);
                Utils::Out::Release::outErr("SQL Server 读取结果失败：" + result.error);
                SQLFreeHandle(SQL_HANDLE_STMT, stmt);
                return result;
            }

            QueryRow row;
            row.reserve(static_cast<size_t>(columnCount));

            for (SQLSMALLINT i = 1; i <= columnCount; ++i)
            {
                bool isNull = false;
                std::string value;
                SQLWCHAR buffer[4096] = {};

                while (true)
                {
                    SQLLEN indicator = 0;
                    rc = SQLGetData(stmt, static_cast<SQLUSMALLINT>(i), SQL_C_WCHAR, buffer,
                                    static_cast<SQLLEN>(sizeof(buffer)), &indicator);

                    if (rc == SQL_NO_DATA)
                    {
                        break;
                    }
                    if (rc == SQL_NULL_DATA)
                    {
                        isNull = true;
                        break;
                    }
                    if (!SQL_SUCCEEDED(rc))
                    {
                        result.status = QueryStatus::Failed;
                        result.error = DiagText(SQL_HANDLE_STMT, stmt);
                        Utils::Out::Release::outErr("SQL Server 获取字段值失败：" + result.error);
                        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
                        return result;
                    }

                    const std::size_t maxUnits = (sizeof(buffer) / sizeof(SQLWCHAR)) - 1;
                    std::size_t units = 0;
                    if (rc == SQL_SUCCESS)
                    {
                        while (units < maxUnits && buffer[units] != 0)
                        {
                            ++units;
                        }
                    }
                    else
                    {
                        units = maxUnits;
                    }
                    std::string chunk;
                    if (!OdbcWideToUtf8(buffer, units, chunk))
                    {
                        result.status = QueryStatus::Failed;
                        result.error = "字段值不是有效的 UTF-16";
                        Utils::Out::Release::outErr("SQL Server 获取字段值失败：" + result.error);
                        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
                        return result;
                    }
                    value += chunk;

                    if (rc == SQL_SUCCESS)
                    {
                        break;
                    }
                    // SQL_SUCCESS_WITH_INFO：通常是数据被缓冲区截断，继续取下一段
                }

                if (isNull)
                {
                    row.emplace_back(std::nullopt);
                }
                else
                {
                    row.emplace_back(std::move(value));
                }
            }

            result.data.rows.push_back(std::move(row));
        }

        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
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
            "select schema_name(t.schema_id) + '.' + t.name from sys.tables t "
            "where t.is_ms_shipped = 0 order by schema_name(t.schema_id), t.name;");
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

    /// @brief 生成 SQL Server 分页 SQL 片段
    std::string Connection::PaginationClause(std::size_t offset, std::size_t limit) const
    {
        return " order by (select null) offset " + std::to_string(offset) + " rows fetch next " +
               std::to_string(limit) + " rows only";
    }

    /// @brief 创建表并追加 SQL Server 表级选项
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

    /// @brief 使用 SELECT 结果创建表（SELECT ... INTO）
    DbResult Connection::CreateAs(const std::string& table, const std::string& selectSql,
                                  const std::string& tableOptions)
    {
        if (!ValidateIdentifier(table) || !ValidateSelectSql(selectSql) ||
            !ValidateDDLFragment(tableOptions, true))
        {
            return DbResult::InvalidParam;
        }

        // SQL Server 的 SELECT INTO 等价于其他数据库的 CTAS；派生表不支持以 WITH 开头的查询
        const std::size_t first = selectSql.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || (selectSql[first] != 's' && selectSql[first] != 'S'))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(64 + table.size() + selectSql.size() + tableOptions.size());
        sql += "select * into ";
        sql += table;
        if (!tableOptions.empty())
        {
            sql += " ";
            sql += tableOptions;
        }
        sql += " from (";
        sql += selectSql;
        sql += ") as [__dbpool_ctas];";
        return ExecuteDDL(sql);
    }

} // namespace Sql::SQLServer
