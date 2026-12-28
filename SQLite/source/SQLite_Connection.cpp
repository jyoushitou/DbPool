/// @file        SQLite/source/SQLite_Connection.cpp
/// @brief       SQLite 后端实现：打开、Ping、执行与通用查询
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "SQLite_Connection.h"

#include <optional>
#include <utility>

namespace Sql::SQLite
{
    namespace
    {
        /// @brief 将 SQLite 动态值类型转换为可读的数据格式名
        const char* SQLiteTypeName(int type)
        {
            switch (type)
            {
            case SQLITE_INTEGER:
                return "INTEGER";
            case SQLITE_FLOAT:
                return "REAL";
            case SQLITE_TEXT:
                return "TEXT";
            case SQLITE_BLOB:
                return "BLOB";
            case SQLITE_NULL:
                return "NULL";
            default:
                return "UNKNOWN";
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
        return true;
    }

    bool Connection::QueryNoReturn(const std::string& sql)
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
            result.error = "SQLite 数据库未连接";
            Utils::Out::Release::outErr(result.error);
            return result;
        }

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr);
        if (rc != SQLITE_OK)
        {
            result.error = sqlite3_errmsg(db);
            Utils::Out::Release::outErr("SQLite 查询准备失败：" + result.error);
            return result;
        }

        // 只有注释/空白的 SQL 可能准备成功但没有语句（stmt == nullptr）
        if (stmt == nullptr)
        {
            SetUpdateLastTime();
            result.ok = true;
            return result;
        }

        const int columns = sqlite3_column_count(stmt);
        result.columns.reserve(static_cast<size_t>(columns));
        result.formats.reserve(static_cast<size_t>(columns));
        for (int i = 0; i < columns; ++i)
        {
            const char* name = sqlite3_column_name(stmt, i);
            result.columns.emplace_back(name != nullptr ? name : "");
            const char* declaredType = sqlite3_column_decltype(stmt, i);
            result.formats.emplace_back(declaredType != nullptr ? declaredType : "");
        }

        bool firstRow = true;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
        {
            if (firstRow)
            {
                for (int i = 0; i < columns; ++i)
                {
                    if (result.formats[static_cast<size_t>(i)].empty())
                    {
                        result.formats[static_cast<size_t>(i)] = SQLiteTypeName(sqlite3_column_type(stmt, i));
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
            result.table.push_back(std::move(row));
        }

        if (rc != SQLITE_DONE)
        {
            result.error = sqlite3_errmsg(db);
            Utils::Out::Release::outErr("SQLite 查询执行失败：" + result.error);
            sqlite3_finalize(stmt);
            return result;
        }

        sqlite3_finalize(stmt);
        SetUpdateLastTime();
        result.ok = true;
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
} // namespace Sql::SQLite
