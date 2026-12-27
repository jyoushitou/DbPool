/// @file        Common/source/Connection.cpp
/// @brief       通用连接基类：连接池元数据、公共操作与返回结果实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "Connection.h"

#include "Utils.h"

namespace Sql
{
    namespace
    {
        /// @brief 标识符首字符是否合法（字母或下划线）
        bool IsIdentifierStart(char c)
        {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
        }

        /// @brief 标识符后续字符是否合法（字母、数字或下划线）
        bool IsIdentifierPart(char c)
        {
            return IsIdentifierStart(c) || (c >= '0' && c <= '9');
        }

        /// @brief 校验简单标识符；允许用点号分隔 schema / table
        bool IsValidIdentifier(const std::string& name)
        {
            if (name.empty())
            {
                return false;
            }

            bool atStart = true;
            for (char c : name)
            {
                if (c == '.')
                {
                    if (atStart)
                    {
                        return false;
                    }
                    atStart = true;
                    continue;
                }

                if (atStart)
                {
                    if (!IsIdentifierStart(c))
                    {
                        return false;
                    }
                    atStart = false;
                }
                else if (!IsIdentifierPart(c))
                {
                    return false;
                }
            }

            return !atStart;
        }

        /// @brief 字符串是否包含 NUL 字节
        bool ContainsNull(const std::string& value)
        {
            return value.find('\0') != std::string::npos;
        }

        /// @brief 校验字段值是否可以安全交给适配组件转义
        bool IsValidValue(const DbValue& value)
        {
            return !value.has_value() || !ContainsNull(*value);
        }

        /// @brief 把底层布尔执行结果转换为通用状态
        DbResult ToDbResult(bool ok)
        {
            return ok ? DbResult::Success : DbResult::Failed;
        }

        /// @brief 构造 WHERE 条件 SQL；多个条件按 AND 组合
        template <typename QuoteFn>
        DbResult BuildConditionsSql(const std::vector<DbCondition>& conditions, QuoteFn&& quote, std::string& out)
        {
            out.clear();
            if (conditions.empty())
            {
                return DbResult::InvalidParam;
            }

            for (std::size_t i = 0; i < conditions.size(); ++i)
            {
                const DbCondition& condition = conditions[i];
                if (!IsValidIdentifier(condition.column) || !IsValidValue(condition.value))
                {
                    return DbResult::InvalidParam;
                }

                if (i != 0)
                {
                    out += " and ";
                }
                out += condition.column;

                if (!condition.value.has_value())
                {
                    if (condition.op == DbCompareOp::Equal)
                    {
                        out += " is null";
                    }
                    else if (condition.op == DbCompareOp::NotEqual)
                    {
                        out += " is not null";
                    }
                    else
                    {
                        return DbResult::InvalidParam;
                    }
                    continue;
                }

                const char* op = nullptr;
                switch (condition.op)
                {
                case DbCompareOp::Equal:
                    op = " = ";
                    break;
                case DbCompareOp::NotEqual:
                    op = " <> ";
                    break;
                case DbCompareOp::Less:
                    op = " < ";
                    break;
                case DbCompareOp::LessEqual:
                    op = " <= ";
                    break;
                case DbCompareOp::Greater:
                    op = " > ";
                    break;
                case DbCompareOp::GreaterEqual:
                    op = " >= ";
                    break;
                case DbCompareOp::Like:
                    op = " like ";
                    break;
                default:
                    return DbResult::InvalidParam;
                }

                std::string literal;
                if (!quote(*condition.value, literal))
                {
                    return DbResult::Failed;
                }

                out += op;
                out += literal;
            }

            return DbResult::Success;
        }
    } // namespace

    Connection::Connection(bool tempConnect)
        : TempConnect(tempConnect), LastUsedTime(Utils::Time::nowTime())
    {
    }

    bool Connection::GetTempConnect() const noexcept
    {
        return TempConnect;
    }

    bool Connection::IsConnected() const noexcept
    {
        return Connecting;
    }

    QueryResult Connection::Query(const std::string& sql)
    {
        if (!rawQueryEnabled_)
        {
            QueryResult result;
            result.error = "Query 已禁用：不允许直接执行裸 SQL";
            Utils::Out::Release::outErr(result.error);
            return result;
        }

        return QueryImpl(sql);
    }

    void Connection::SetRawQueryEnabled(bool enabled) noexcept
    {
        rawQueryEnabled_ = enabled;
    }

    bool Connection::IsRawQueryEnabled() const noexcept
    {
        return rawQueryEnabled_;
    }

    DbResult Connection::Insert(const std::string& table, const std::vector<DbFieldValue>& fields)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!IsValidIdentifier(table) || fields.empty())
        {
            return DbResult::InvalidParam;
        }

        std::string columns;
        std::string values;
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            const DbFieldValue& field = fields[i];
            if (!IsValidIdentifier(field.column) || !IsValidValue(field.value))
            {
                return DbResult::InvalidParam;
            }

            std::string literal;
            if (!QuoteValue(field.value, literal))
            {
                return DbResult::Failed;
            }

            if (i != 0)
            {
                columns += ", ";
                values += ", ";
            }
            columns += field.column;
            values += literal;
        }

        return ToDbResult(QueryNoReturn("insert into " + table + " (" + columns + ") values (" + values + ");"));
    }

    DbResult Connection::Update(const std::string& table, const std::vector<DbFieldValue>& fields,
                                const std::vector<DbCondition>& conditions)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!IsValidIdentifier(table) || fields.empty())
        {
            return DbResult::InvalidParam;
        }

        std::string assignments;
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            const DbFieldValue& field = fields[i];
            if (!IsValidIdentifier(field.column) || !IsValidValue(field.value))
            {
                return DbResult::InvalidParam;
            }

            std::string literal;
            if (!QuoteValue(field.value, literal))
            {
                return DbResult::Failed;
            }

            if (i != 0)
            {
                assignments += ", ";
            }
            assignments += field.column + " = " + literal;
        }

        std::string where;
        const DbResult conditionStatus = BuildConditionsSql(
            conditions, [this](const DbValue& value, std::string& literal) { return QuoteValue(value, literal); },
            where);
        if (conditionStatus != DbResult::Success)
        {
            return conditionStatus;
        }

        return ToDbResult(QueryNoReturn("update " + table + " set " + assignments + " where " + where));
    }

    DbResult Connection::Delete(const std::string& table)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!IsValidIdentifier(table))
        {
            return DbResult::InvalidParam;
        }

        return ToDbResult(QueryNoReturn("delete from " + table));
    }

    DbResult Connection::DeleteWhere(const std::string& table, const std::vector<DbCondition>& conditions)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!IsValidIdentifier(table))
        {
            return DbResult::InvalidParam;
        }

        std::string where;
        const DbResult conditionStatus = BuildConditionsSql(
            conditions, [this](const DbValue& value, std::string& literal) { return QuoteValue(value, literal); },
            where);
        if (conditionStatus != DbResult::Success)
        {
            return conditionStatus;
        }

        return ToDbResult(QueryNoReturn("delete from " + table + " where " + where));
    }

    DbResult Connection::Create(const std::string& table, const std::string& definition)
    {
        if (!IsValidIdentifier(table) || definition.empty() || ContainsNull(definition))
        {
            return DbResult::InvalidParam;
        }

        return ExecuteDDL("create table " + table + " (" + definition + ");");
    }

    DbResult Connection::Alter(const std::string& table, const std::string& action)
    {
        if (!IsValidIdentifier(table) || action.empty() || ContainsNull(action))
        {
            return DbResult::InvalidParam;
        }

        return ExecuteDDL("alter table " + table + " " + action + ";");
    }

    DbResult Connection::Drop(const std::string& table)
    {
        if (!IsValidIdentifier(table))
        {
            return DbResult::InvalidParam;
        }

        return ExecuteDDL("drop table " + table + ";");
    }

    DbResult Connection::ExecuteDDL(const std::string& sql)
    {
        if (!ddlEnabled_)
        {
            Utils::Out::Release::outErr("DDL 接口已禁用，拒绝执行 DDL");
            return DbResult::Disabled;
        }

        if (sql.empty() || ContainsNull(sql))
        {
            return DbResult::InvalidParam;
        }

        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }

        return ToDbResult(QueryNoReturn(sql));
    }

    void Connection::SetDDLEnabled(bool enabled) noexcept
    {
        ddlEnabled_ = enabled;
    }

    bool Connection::IsDDLEnabled() const noexcept
    {
        return ddlEnabled_;
    }

    long long Connection::GetLastSeconds() const noexcept
    {
        return static_cast<long long>(Utils::Time::computeTime(LastUsedTime));
    }

    void Connection::SetUpdateLastTime() noexcept
    {
        LastUsedTime = Utils::Time::nowTime();
    }
} // namespace Sql
