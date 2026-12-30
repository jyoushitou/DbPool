/// @file        SQLite/source/SQLite_Connection.cpp
/// @brief       SQLite 后端实现：打开、Ping、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "SQLite_Connection.h"

#include <cctype>
#include <optional>
#include <string>
#include <utility>

namespace Sql::SQLite
{
    namespace
    {
        /// @brief 将 SQLite 动态值类型映射为通用数据类型枚举
        DbType SQLiteValueType(int type)
        {
            switch (type)
            {
            case SQLITE_INTEGER:
                return DbType::Int32;
            case SQLITE_FLOAT:
                return DbType::Double;
            case SQLITE_TEXT:
                return DbType::String;
            case SQLITE_BLOB:
                return DbType::Binary;
            case SQLITE_NULL:
                return DbType::Null;
            default:
                return DbType::Unknown;
            }
        }

        /// @brief 将 SQLite 声明的列类型映射为通用数据类型枚举
        DbType SQLiteDeclaredType(const char* declared)
        {
            if (declared == nullptr)
            {
                return DbType::Unknown;
            }

            std::string type;
            for (const char* p = declared; *p != '\0' && *p != '('; ++p)
            {
                const unsigned char c = static_cast<unsigned char>(*p);
                if (!std::isspace(c))
                {
                    type += static_cast<char>(std::toupper(c));
                }
            }
            if (type.empty())
            {
                return DbType::Unknown;
            }

            const auto contains = [&type](const char* token)
            { return type.find(token) != std::string::npos; };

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
                return DbType::Int32;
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

        sqlite3* handle = nullptr;
        const int rc = sqlite3_open_v2(config.path.c_str(), &handle, config.openFlags, nullptr);
        if (rc != SQLITE_OK)
        {
            const std::string message = handle ? sqlite3_errmsg(handle) : sqlite3_errstr(rc);
            Utils::Out::Release::outErr("SQLite 打开失败：" + message);
            if (handle != nullptr)
            {
                sqlite3_close_v2(handle);
            }
            return false;
        }

        db = handle;
        sqlite3_busy_timeout(db, config.busyTimeoutMs);

        if (config.foreignKeys)
        {
            char* errorMessage = nullptr;
            if (sqlite3_exec(db, "PRAGMA foreign_keys = ON;", nullptr, nullptr, &errorMessage) != SQLITE_OK)
            {
                Utils::Out::Release::outErr("SQLite 启用外键失败：" +
                                            std::string(errorMessage != nullptr ? errorMessage : "未知错误"));
                sqlite3_free(errorMessage);
                sqlite3_close_v2(db);
                db = nullptr;
                Connecting = false;
                return false;
            }
            sqlite3_free(errorMessage);
        }

        Connecting = true;
        SetUpdateLastTime();
        RefreshTableStructures();
        return true;
    }

    void Connection::DisConnect()
    {
        if (db != nullptr)
        {
            sqlite3_close_v2(db);
            db = nullptr;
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
        if (db == nullptr || !Connecting)
        {
            return false;
        }

        char* errorMessage = nullptr;
        const int rc = sqlite3_exec(db, "SELECT 1;", nullptr, nullptr, &errorMessage);
        if (rc != SQLITE_OK)
        {
            Utils::Out::Release::outErr("SQLite Ping 失败：" +
                                        std::string(errorMessage != nullptr ? errorMessage : sqlite3_errmsg(db)));
            sqlite3_free(errorMessage);
            Connecting = false;
            return false;
        }

        sqlite3_free(errorMessage);
        SetUpdateLastTime();
        return true;
    }

bool Connection::QueryNoReturnImpl(const std::string& sql)
    {
        if (db == nullptr || !Connecting)
        {
            Utils::Out::Release::outErr("SQLite 数据库未连接，请先连接");
            return false;
        }

        char* errorMessage = nullptr;
        const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &errorMessage);
        if (rc != SQLITE_OK)
        {
            Utils::Out::Release::outErr("SQLite 执行失败：" +
                                        std::string(errorMessage != nullptr ? errorMessage : sqlite3_errmsg(db)));
            sqlite3_free(errorMessage);
            return false;
        }

        sqlite3_free(errorMessage);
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

        if (db == nullptr || !Connecting)
        {
            result.status = QueryStatus::NotConnected;
            result.error = "SQLite 数据库未连接";
            Utils::Out::Release::outErr(result.error);
            return result;
        }

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr);
        if (rc != SQLITE_OK)
        {
            result.status = QueryStatus::Failed;
            result.error = sqlite3_errmsg(db);
            Utils::Out::Release::outErr("SQLite 查询准备失败：" + result.error);
            return result;
        }

        // 只有注释/空白的 SQL 可能准备成功但没有语句（stmt == nullptr）
        if (stmt == nullptr)
        {
            SetUpdateLastTime();
            result.ok = true;
            result.status = QueryStatus::Success;
            return result;
        }

        const int columns = sqlite3_column_count(stmt);
        result.data.table.columns.reserve(static_cast<size_t>(columns));
        result.data.table.formats.reserve(static_cast<size_t>(columns));
        result.data.table.constraints.reserve(static_cast<size_t>(columns));
        for (int i = 0; i < columns; ++i)
        {
            const char* name = sqlite3_column_name(stmt, i);
            result.data.table.columns.emplace_back(name != nullptr ? name : "");
            const char* declaredType = sqlite3_column_decltype(stmt, i);
            result.data.table.formats.emplace_back(SQLiteDeclaredType(declaredType));

            QueryColumnConstraint constraint;
            const char* databaseName = sqlite3_column_database_name(stmt, i);
            const char* tableName = sqlite3_column_table_name(stmt, i);
            const char* originName = sqlite3_column_origin_name(stmt, i);
            if (tableName != nullptr && originName != nullptr)
            {
                const char* columnType = nullptr;
                const char* collation = nullptr;
                int notNull = 0;
                int primaryKey = 0;
                int autoIncrement = 0;
                if (sqlite3_table_column_metadata(db, databaseName, tableName, originName, &columnType, &collation,
                                                  &notNull, &primaryKey, &autoIncrement) == SQLITE_OK)
                {
                    constraint.nullable = notNull == 0;
                    constraint.primaryKey = primaryKey != 0;
                    constraint.autoIncrement = autoIncrement != 0;
                }
            }
            result.data.table.constraints.push_back(std::move(constraint));
        }

        bool firstRow = true;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
        {
            if (firstRow)
            {
                for (int i = 0; i < columns; ++i)
                {
                    if (result.data.table.formats[static_cast<size_t>(i)] == DbType::Unknown)
                    {
                        result.data.table.formats[static_cast<size_t>(i)] =
                            SQLiteValueType(sqlite3_column_type(stmt, i));
                    }
                }
                firstRow = false;
            }

            QueryRow row;
            row.reserve(static_cast<size_t>(columns));
            for (int i = 0; i < columns; ++i)
            {
                if (sqlite3_column_type(stmt, i) == SQLITE_NULL)
                {
                    row.emplace_back(std::nullopt);
                    continue;
                }

                const unsigned char* text = sqlite3_column_text(stmt, i);
                const int bytes = sqlite3_column_bytes(stmt, i);
                if (text == nullptr)
                {
                    row.emplace_back(std::nullopt);
                }
                else
                {
                    row.emplace_back(std::string(reinterpret_cast<const char*>(text), static_cast<size_t>(bytes)));
                }
            }
            result.data.rows.push_back(std::move(row));
        }

        if (rc != SQLITE_DONE)
        {
            result.status = QueryStatus::Failed;
            result.error = sqlite3_errmsg(db);
            Utils::Out::Release::outErr("SQLite 查询执行失败：" + result.error);
            sqlite3_finalize(stmt);
            return result;
        }

        sqlite3_finalize(stmt);
        SetUpdateLastTime();
        result.ok = true;
        result.status = QueryStatus::Success;
        return result;
    }

    long long Connection::Changes() const noexcept
    {
        return db != nullptr ? static_cast<long long>(sqlite3_changes(db)) : 0;
    }

    long long Connection::LastInsertId() const noexcept
    {
        return db != nullptr ? static_cast<long long>(sqlite3_last_insert_rowid(db)) : 0;
    }

    /// @brief 查询当前数据库中的所有表名
    bool Connection::QueryTableNames(std::vector<std::string>& names)
    {
        names.clear();
        QueryResult result = QueryImpl(
            "select name from sqlite_master where type = 'table' and name not like 'sqlite_%' order by name;");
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

    /// @brief 创建表并追加 SQLite 表级选项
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

    /// @brief 使用 SELECT 结果创建表（CREATE TABLE ... AS SELECT）
    DbResult Connection::CreateAs(const std::string& table, const std::string& selectSql)
    {
        if (!ValidateIdentifier(table) || !ValidateSelectSql(selectSql))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(32 + table.size() + selectSql.size());
        sql += "create table ";
        sql += table;
        sql += " as ";
        sql += selectSql;
        sql += ";";
        return ExecuteDDL(sql);
    }
} // namespace Sql::SQLite
