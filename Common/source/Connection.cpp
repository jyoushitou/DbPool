/// @file        Common/source/Connection.cpp
/// @brief       通用连接基类：连接池元数据、公共操作与返回结果实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "Connection.h"

#include "DbPool.h"
#include "Utils.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <system_error>
#include <utility>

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

        /// @brief 设置可选的校验失败原因
        void SetError(std::string* error, const char* message)
        {
            if (error != nullptr)
            {
                *error = message;
            }
        }

        /// @brief 在表结构中查找列下标
        bool FindColumnIndex(const QueryTable& table, const std::string& column, std::size_t& index)
        {
            for (std::size_t i = 0; i < table.columns.size(); ++i)
            {
                if (table.columns[i] == column)
                {
                    index = i;
                    return true;
                }
            }
            return false;
        }

        /// @brief 不区分大小写比较 ASCII 字符串
        bool EqualsIgnoreCase(const std::string& value, const char* expected)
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

        /// @brief 解析有符号 64 位整数（允许前导 +）
        bool ParseSignedInteger(const std::string& text, std::int64_t& value)
        {
            if (text.empty())
            {
                return false;
            }
            const char* begin = text.data();
            const char* end = begin + text.size();
            if (*begin == '+')
            {
                ++begin;
                if (begin == end)
                {
                    return false;
                }
            }
            const auto result = std::from_chars(begin, end, value);
            return result.ec == std::errc() && result.ptr == end;
        }

        /// @brief 解析无符号 64 位整数（允许前导 +）
        bool ParseUnsignedInteger(const std::string& text, std::uint64_t& value)
        {
            if (text.empty())
            {
                return false;
            }
            const char* begin = text.data();
            const char* end = begin + text.size();
            if (*begin == '+')
            {
                ++begin;
                if (begin == end)
                {
                    return false;
                }
            }
            const auto result = std::from_chars(begin, end, value);
            return result.ec == std::errc() && result.ptr == end;
        }

        /// @brief 解析有限浮点数（允许前导 +）
        bool ParseFloating(const std::string& text, double& value)
        {
            if (text.empty())
            {
                return false;
            }
            const char* begin = text.data();
            const char* end = begin + text.size();
            if (*begin == '+')
            {
                ++begin;
                if (begin == end)
                {
                    return false;
                }
            }
            const auto result = std::from_chars(begin, end, value);
            return result.ec == std::errc() && result.ptr == end && std::isfinite(value);
        }

        /// @brief 校验整型值的格式与范围
        bool ValidateIntegerValue(const std::string& text, DbType type, bool unsignedType)
        {
            if (unsignedType)
            {
                std::uint64_t value = 0;
                if (!ParseUnsignedInteger(text, value))
                {
                    return false;
                }

                std::uint64_t maxValue = 0;
                switch (type)
                {
                case DbType::Int8:
                    maxValue = std::numeric_limits<std::uint8_t>::max();
                    break;
                case DbType::Int16:
                    maxValue = std::numeric_limits<std::uint16_t>::max();
                    break;
                case DbType::Int32:
                    maxValue = std::numeric_limits<std::uint32_t>::max();
                    break;
                case DbType::Int64:
                    maxValue = std::numeric_limits<std::uint64_t>::max();
                    break;
                default:
                    return false;
                }
                return value <= maxValue;
            }

            std::int64_t value = 0;
            if (!ParseSignedInteger(text, value))
            {
                return false;
            }

            std::int64_t minValue = 0;
            std::int64_t maxValue = 0;
            switch (type)
            {
            case DbType::Int8:
                minValue = std::numeric_limits<std::int8_t>::min();
                maxValue = std::numeric_limits<std::int8_t>::max();
                break;
            case DbType::Int16:
                minValue = std::numeric_limits<std::int16_t>::min();
                maxValue = std::numeric_limits<std::int16_t>::max();
                break;
            case DbType::Int32:
                minValue = std::numeric_limits<std::int32_t>::min();
                maxValue = std::numeric_limits<std::int32_t>::max();
                break;
            case DbType::Int64:
                minValue = std::numeric_limits<std::int64_t>::min();
                maxValue = std::numeric_limits<std::int64_t>::max();
                break;
            default:
                return false;
            }
            return value >= minValue && value <= maxValue;
        }

        /// @brief 校验定点数的字符串格式、无符号与小数位
        bool ValidateDecimalValue(const std::string& text, bool unsignedType, unsigned int maxDecimals)
        {
            if (text.empty())
            {
                return false;
            }

            std::size_t index = 0;
            if (text[index] == '+' || text[index] == '-')
            {
                if (text[index] == '-' && unsignedType)
                {
                    return false;
                }
                ++index;
            }

            std::size_t integerDigits = 0;
            while (index < text.size() && text[index] >= '0' && text[index] <= '9')
            {
                ++index;
                ++integerDigits;
            }

            std::size_t fractionDigits = 0;
            if (index < text.size() && text[index] == '.')
            {
                ++index;
                while (index < text.size() && text[index] >= '0' && text[index] <= '9')
                {
                    ++index;
                    ++fractionDigits;
                }
            }

            if (index != text.size() || integerDigits + fractionDigits == 0)
            {
                return false;
            }
            if (maxDecimals > 0 && fractionDigits > maxDecimals)
            {
                return false;
            }
            return true;
        }

        /// @brief 把底层布尔执行结果转换为通用状态
        DbResult ToDbResult(bool ok)
        {
            return ok ? DbResult::Success : DbResult::Failed;
        }

        /// @brief SQL 空白字符
        bool IsSqlWhitespace(char c)
        {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
        }

        /// @brief SQL 标识符字符（用于关键字边界和 dollar-quote 判断）
        bool IsSqlIdentifierPart(char c)
        {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '_';
        }

        /// @brief 跳过 SQL 空白字符
        std::size_t SkipSqlWhitespace(const std::string& sql, std::size_t index)
        {
            while (index < sql.size() && IsSqlWhitespace(sql[index]))
            {
                ++index;
            }
            return index;
        }

        /// @brief 判断位置 index 处是否为指定 SQL 关键字（不区分大小写，要求完整单词）
        bool HasSqlKeywordAt(const std::string& sql, std::size_t index, const char* keyword)
        {
            const std::size_t length = std::strlen(keyword);
            if (index > sql.size() || sql.size() - index < length)
            {
                return false;
            }
            for (std::size_t i = 0; i < length; ++i)
            {
                char c = sql[index + i];
                if (c >= 'A' && c <= 'Z')
                {
                    c = static_cast<char>(c - 'A' + 'a');
                }
                if (c != keyword[i])
                {
                    return false;
                }
            }
            return index + length == sql.size() || !IsSqlIdentifierPart(sql[index + length]);
        }

        /// @brief 尝试解析 PostgreSQL dollar-quote 起始标记
        bool ParseDollarQuoteDelimiter(const std::string& sql, std::size_t index, std::string& delimiter)
        {
            if (index >= sql.size() || sql[index] != '$' ||
                (index > 0 && IsSqlIdentifierPart(sql[index - 1])))
            {
                return false;
            }

            std::size_t cursor = index + 1;
            if (cursor < sql.size() && sql[cursor] != '$')
            {
                const char first = sql[cursor];
                if (!((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z') || first == '_'))
                {
                    return false;
                }
                ++cursor;
                while (cursor < sql.size() && IsSqlIdentifierPart(sql[cursor]))
                {
                    ++cursor;
                }
                if (cursor >= sql.size() || sql[cursor] != '$')
                {
                    return false;
                }
            }
            if (cursor >= sql.size() || sql[cursor] != '$')
            {
                return false;
            }

            delimiter.assign(sql, index, cursor - index + 1);
            return true;
        }

        /// @brief 扫描 SQL 是否包含越出片段边界的语法
        bool ScanSqlSafety(const std::string& sql, bool allowTrailingSemicolon, bool allowEmpty)
        {
            if (sql.find('\0') != std::string::npos)
            {
                return false;
            }

            enum class QuoteMode
            {
                None,
                Single,
                Double,
                Backtick,
                Bracket,
                Dollar
            };

            QuoteMode mode = QuoteMode::None;
            std::string dollarDelimiter;
            std::size_t parenDepth = 0;
            bool hasContent = false;
            bool terminated = false;

            for (std::size_t i = 0; i < sql.size(); ++i)
            {
                const char c = sql[i];
                if (terminated)
                {
                    if (!IsSqlWhitespace(c))
                    {
                        return false;
                    }
                    continue;
                }

                if (mode == QuoteMode::Single)
                {
                    if (c == '\'')
                    {
                        if (i + 1 < sql.size() && sql[i + 1] == '\'')
                        {
                            ++i;
                        }
                        else
                        {
                            mode = QuoteMode::None;
                        }
                    }
                    continue;
                }
                if (mode == QuoteMode::Double)
                {
                    if (c == '"')
                    {
                        if (i + 1 < sql.size() && sql[i + 1] == '"')
                        {
                            ++i;
                        }
                        else
                        {
                            mode = QuoteMode::None;
                        }
                    }
                    continue;
                }
                if (mode == QuoteMode::Backtick)
                {
                    if (c == '`')
                    {
                        if (i + 1 < sql.size() && sql[i + 1] == '`')
                        {
                            ++i;
                        }
                        else
                        {
                            mode = QuoteMode::None;
                        }
                    }
                    continue;
                }
                if (mode == QuoteMode::Bracket)
                {
                    if (c == ']')
                    {
                        if (i + 1 < sql.size() && sql[i + 1] == ']')
                        {
                            ++i;
                        }
                        else
                        {
                            mode = QuoteMode::None;
                        }
                    }
                    continue;
                }
                if (mode == QuoteMode::Dollar)
                {
                    if (i + dollarDelimiter.size() <= sql.size() &&
                        sql.compare(i, dollarDelimiter.size(), dollarDelimiter) == 0)
                    {
                        i += dollarDelimiter.size() - 1;
                        mode = QuoteMode::None;
                    }
                    continue;
                }

                if (IsSqlWhitespace(c))
                {
                    continue;
                }
                if (c == ';')
                {
                    if (!allowTrailingSemicolon || !hasContent || parenDepth != 0 ||
                        SkipSqlWhitespace(sql, i + 1) != sql.size())
                    {
                        return false;
                    }
                    terminated = true;
                    continue;
                }

                hasContent = true;
                if (c == '\'')
                {
                    mode = QuoteMode::Single;
                    continue;
                }
                if (c == '"')
                {
                    mode = QuoteMode::Double;
                    continue;
                }
                if (c == '`')
                {
                    mode = QuoteMode::Backtick;
                    continue;
                }
                if (c == '[')
                {
                    mode = QuoteMode::Bracket;
                    continue;
                }
                if ((c == '-' && i + 1 < sql.size() && sql[i + 1] == '-') ||
                    (c == '/' && i + 1 < sql.size() && sql[i + 1] == '*') ||
                    (c == '*' && i + 1 < sql.size() && sql[i + 1] == '/'))
                {
                    return false;
                }
                if (c == '(')
                {
                    ++parenDepth;
                    continue;
                }
                if (c == ')')
                {
                    if (parenDepth == 0)
                    {
                        return false;
                    }
                    --parenDepth;
                    continue;
                }
                if (c == '$')
                {
                    std::string delimiter;
                    if (ParseDollarQuoteDelimiter(sql, i, delimiter))
                    {
                        dollarDelimiter = std::move(delimiter);
                        mode = QuoteMode::Dollar;
                        i += dollarDelimiter.size() - 1;
                    }
                }
            }

            if (mode != QuoteMode::None || parenDepth != 0)
            {
                return false;
            }
            return hasContent || allowEmpty;
        }

    } // namespace

    bool Connection::ValidateIdentifier(const std::string& name)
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

    bool Connection::ValidateIdentifierList(const std::string& list, bool allowStar)
    {
        if (allowStar && list == "*")
        {
            return true;
        }
        if (list.empty())
        {
            return false;
        }

        std::size_t start = 0;
        while (true)
        {
            const std::size_t comma = list.find(',', start);
            const std::size_t end = (comma == std::string::npos) ? list.size() : comma;
            std::string item = list.substr(start, end - start);

            const std::size_t first = item.find_first_not_of(" \t\r\n");
            if (first == std::string::npos)
            {
                return false;
            }
            const std::size_t last = item.find_last_not_of(" \t\r\n");
            item = item.substr(first, last - first + 1);
            if (!ValidateIdentifier(item))
            {
                return false;
            }

            if (comma == std::string::npos)
            {
                break;
            }
            start = comma + 1;
        }

        return true;
    }

    bool Connection::ValidateDDLFragment(const std::string& fragment, bool allowEmpty)
    {
        return ScanSqlSafety(fragment, false, allowEmpty);
    }

    bool Connection::ValidateSelectSql(const std::string& sql)
    {
        if (!ScanSqlSafety(sql, false, false))
        {
            return false;
        }

        const std::size_t start = SkipSqlWhitespace(sql, 0);
        return HasSqlKeywordAt(sql, start, "select") || HasSqlKeywordAt(sql, start, "with");
    }

    bool Connection::ValidateDDLStatement(const std::string& sql)
    {
        return ScanSqlSafety(sql, true, false);
    }

    DbResult Connection::BuildConditionsSql(const std::vector<DbCondition>& conditions, std::string& out) const
    {
        out.clear();
        if (conditions.empty())
        {
            return DbResult::InvalidParam;
        }

        for (std::size_t i = 0; i < conditions.size(); ++i)
        {
            const DbCondition& condition = conditions[i];
            if (!ValidateIdentifier(condition.column) || !IsValidValue(condition.value))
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
            if (!QuoteValue(*condition.value, literal))
            {
                return DbResult::Failed;
            }

            out += op;
            out += literal;
        }

        return DbResult::Success;
    }

    bool Connection::ValidateValue(const DbValue& value, DbType type, const QueryColumnConstraint& constraint,
                                   std::string* error) const
    {
        if (error != nullptr)
        {
            error->clear();
        }

        if (!IsValidValue(value))
        {
            SetError(error, "值包含非法的 NUL 字节");
            return false;
        }

        if (!value.has_value())
        {
            if (constraint.nullable || constraint.autoIncrement)
            {
                return true;
            }
            SetError(error, "列不允许 NULL");
            return false;
        }

        const std::string& text = *value;
        switch (type)
        {
        case DbType::Null:
            SetError(error, "列类型为 NULL，不能传入非 NULL 值");
            return false;
        case DbType::Boolean:
            if (text == "0" || text == "1" || EqualsIgnoreCase(text, "true") || EqualsIgnoreCase(text, "false"))
            {
                return true;
            }
            SetError(error, "值不是合法的布尔值");
            return false;
        case DbType::Int8:
        case DbType::Int16:
        case DbType::Int32:
        case DbType::Int64:
            if (!ValidateIntegerValue(text, type, constraint.unsignedType))
            {
                SetError(error, "值不符合整数类型或超出范围");
                return false;
            }
            return true;
        case DbType::Float:
        case DbType::Double:
        {
            double parsed = 0.0;
            if (!ParseFloating(text, parsed))
            {
                SetError(error, "值不是合法的浮点数");
                return false;
            }
            if (constraint.unsignedType && parsed < 0.0)
            {
                SetError(error, "无符号列不能接受负数");
                return false;
            }
            if (type == DbType::Float && std::fabs(parsed) > static_cast<double>(std::numeric_limits<float>::max()))
            {
                SetError(error, "值超出单精度浮点范围");
                return false;
            }
            return true;
        }
        case DbType::Decimal:
            if (!ValidateDecimalValue(text, constraint.unsignedType, constraint.decimals))
            {
                SetError(error, "值不符合定点数类型或小数位约束");
                return false;
            }
            return true;
        case DbType::String:
        case DbType::Binary:
            if (constraint.maxLength > 0 && text.size() > constraint.maxLength)
            {
                SetError(error, "值长度超过列约束");
                return false;
            }
            return true;
        case DbType::Bit:
            if (!ValidateIntegerValue(text, DbType::Int64, true))
            {
                SetError(error, "值不符合位字段类型");
                return false;
            }
            return true;
        case DbType::Date:
        case DbType::Time:
        case DbType::DateTime:
        case DbType::Json:
        case DbType::Uuid:
            if (text.empty())
            {
                SetError(error, "值不能为空");
                return false;
            }
            if ((type == DbType::Json || type == DbType::Uuid) && constraint.maxLength > 0 &&
                text.size() > constraint.maxLength)
            {
                SetError(error, "值长度超过列约束");
                return false;
            }
            return true;
        case DbType::Other:
        case DbType::Unknown:
            return true;
        default:
            return true;
        }
    }

    const QueryTable* Connection::FindTableStructure(const std::string& table)
    {
        const auto cached = tableStructures.find(table);
        if (cached != tableStructures.end() && !cached->second.columns.empty())
        {
            return &cached->second;
        }

        if (!IsConnected() || !ValidateIdentifier(table))
        {
            return nullptr;
        }

        QueryTable structure = QueryTableStructure(table);
        if (structure.columns.empty())
        {
            return nullptr;
        }
        structure.name = table;
        const auto inserted = tableStructures.insert_or_assign(table, std::move(structure)).first;
        return &inserted->second;
    }

    bool Connection::ValidateTableFields(const QueryTable& table, const std::vector<DbFieldValue>& fields,
                                         std::string* error) const
    {
        if (error != nullptr)
        {
            error->clear();
        }

        QueryColumnConstraint fallbackConstraint;
        for (const DbFieldValue& field : fields)
        {
            std::size_t index = 0;
            if (!FindColumnIndex(table, field.column, index))
            {
                if (error != nullptr)
                {
                    *error = "列不存在：" + field.column;
                }
                return false;
            }

            const DbType type = index < table.formats.size() ? table.formats[index] : DbType::Unknown;
            const QueryColumnConstraint& constraint =
                index < table.constraints.size() ? table.constraints[index] : fallbackConstraint;
            std::string valueError;
            if (!ValidateValue(field.value, type, constraint, &valueError))
            {
                if (error != nullptr)
                {
                    *error = "列 " + field.column + " 的值非法：" + valueError;
                }
                return false;
            }
        }
        return true;
    }

    bool Connection::ValidateTableConditions(const QueryTable& table, const std::vector<DbCondition>& conditions,
                                             std::string* error) const
    {
        if (error != nullptr)
        {
            error->clear();
        }

        QueryColumnConstraint fallbackConstraint;
        for (const DbCondition& condition : conditions)
        {
            std::size_t index = 0;
            if (!FindColumnIndex(table, condition.column, index))
            {
                if (error != nullptr)
                {
                    *error = "条件列不存在：" + condition.column;
                }
                return false;
            }
            if (!condition.value.has_value())
            {
                continue;
            }

            const DbType type = index < table.formats.size() ? table.formats[index] : DbType::Unknown;
            const QueryColumnConstraint& constraint =
                index < table.constraints.size() ? table.constraints[index] : fallbackConstraint;
            std::string valueError;
            if (!ValidateValue(*condition.value, type, constraint, &valueError))
            {
                if (error != nullptr)
                {
                    *error = "条件列 " + condition.column + " 的值非法：" + valueError;
                }
                return false;
            }
        }
        return true;
    }

    QueryTable Connection::QueryTableStructure(const std::string& table)
    {
        if (!ValidateIdentifier(table))
        {
            return QueryTable{};
        }

        QueryResult result = QueryImpl("select * from " + table + " where 1 = 0;");
        if (!result.ok)
        {
            return QueryTable{};
        }
        QueryTable structure = std::move(result.data.table);
        structure.name = table;
        return structure;
    }

    bool Connection::RefreshTableStructures()
    {
        tableStructures.clear();
        if (!IsConnected())
        {
            return false;
        }

        std::vector<std::string> names;
        if (!QueryTableNames(names))
        {
            return false;
        }
        tableStructures.reserve(names.size());

        bool loadedAll = true;
        for (const std::string& name : names)
        {
            QueryTable structure = QueryTableStructure(name);
            if (structure.columns.empty())
            {
                loadedAll = false;
                continue;
            }
            structure.name = name;
            tableStructures.insert_or_assign(name, std::move(structure));
        }
        return loadedAll;
    }

    const QueryTableMap& Connection::GetTableStructures() const noexcept
    {
        return tableStructures;
    }

    void Connection::SetTableStructures(QueryTableMap structures)
    {
        for (auto& entry : structures)
        {
            entry.second.name = entry.first;
        }
        tableStructures = std::move(structures);
    }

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

    bool Connection::BuildPaginationSql(const QueryPage& page, std::string& clause, QueryResult& result) const
    {
        clause.clear();
        if (page.pageSize == 0)
        {
            if (forcePaginationEnabled_)
            {
                result = QueryResult{};
                result.status = QueryStatus::InvalidParam;
                result.error = "强制分页已开启：查询必须指定分页参数";
                return false;
            }
            return true;
        }

        if (page.page == 0)
        {
            result = QueryResult{};
            result.status = QueryStatus::InvalidParam;
            result.error = "分页参数非法：页码必须从 1 开始";
            return false;
        }
        if (page.page - 1 > std::numeric_limits<std::size_t>::max() / page.pageSize)
        {
            result = QueryResult{};
            result.status = QueryStatus::InvalidParam;
            result.error = "分页参数非法：分页偏移量溢出";
            return false;
        }

        const std::size_t offset = (page.page - 1) * page.pageSize;
        clause = PaginationClause(offset, page.pageSize);
        return true;
    }

    std::string Connection::PaginationClause(std::size_t offset, std::size_t limit) const
    {
        return " limit " + std::to_string(limit) + " offset " + std::to_string(offset);
    }

    std::string Connection::BuildSelectWhereSql(const std::string& columns, const std::string& tables,
                                                const std::vector<DbCondition>& conditions, const QueryPage& page,
                                                QueryResult& result) const
    {
        if (!ValidateIdentifier(tables) || !ValidateIdentifierList(columns, true))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return {};
        }

        std::string where;
        const DbResult conditionStatus = BuildConditionsSql(conditions, where);
        if (conditionStatus != DbResult::Success)
        {
            result.status =
                conditionStatus == DbResult::InvalidParam ? QueryStatus::InvalidParam : QueryStatus::Failed;
            result.error = "查询条件校验失败";
            return {};
        }

        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return {};
        }
        return "select " + columns + " from " + tables + " where " + where + pagination + ";";
    }

    bool Connection::CheckRawQueryEnabled(QueryResult& result, const char* operation) const
    {
        if (rawQueryEnabled_)
        {
            return true;
        }

        result = QueryResult{};
        result.status = QueryStatus::Disabled;
        result.error = std::string(operation != nullptr ? operation : "Query") + " 已禁用：不允许直接执行裸 SQL";
        Utils::Out::Release::outErr(result.error);
        return false;
    }

    QueryResult Connection::Query(const std::string& sql)
    {
        QueryResult result;
        if (!CheckRawQueryEnabled(result, "Query"))
        {
            return result;
        }

        return QueryWithReport(sql);
    }

    /// @brief 执行后端查询，成功时按语句类型上报所属连接池
    QueryResult Connection::QueryWithReport(const std::string& sql)
    {
        QueryResult result = QueryImpl(sql);
        if (result.ok && ownerPool_ != nullptr)
        {
            ownerPool_->RecordConnectionQuery(sql, result);
        }
        return result;
    }

    /// @brief 执行无结果集 SQL，成功后通知所属连接池
    bool Connection::QueryNoReturn(const std::string& sql)
    {
        return ExecuteNoReturn(sql, std::string());
    }

    /// @brief 执行无结果集 SQL，成功后按已知表名或原始 SQL 通知所属连接池
    bool Connection::ExecuteNoReturn(const std::string& sql, const std::string& modifiedTable)
    {
        const bool result = QueryNoReturnImpl(sql);
        if (result && ownerPool_ != nullptr)
        {
            if (modifiedTable.empty())
            {
                ownerPool_->RecordConnectionWrite(sql);
            }
            else
            {
                ownerPool_->RecordConnectionTableWrite(modifiedTable);
            }
        }
        return result;
    }

    QueryResult Connection::Select(const std::string& columns, const std::string& tables, const QueryPage& page)
    {
        QueryResult result;
        if (!CheckRawQueryEnabled(result, "Select"))
        {
            return result;
        }
        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return QueryWithReport("select " + columns + " from " + tables + pagination + ";");
    }

    QueryResult Connection::Select(const std::vector<std::string>& columns, const std::string& table,
                                   const QueryPage& page)
    {
        QueryResult result;
        if (columns.empty())
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string columnList;
        if (columns.size() == 1 && columns[0] == "*")
        {
            columnList = "*";
        }
        else
        {
            for (std::size_t i = 0; i < columns.size(); ++i)
            {
                if (!ValidateIdentifier(columns[i]))
                {
                    result.status = QueryStatus::InvalidParam;
                    result.error = "查询参数校验失败";
                    return result;
                }
                if (i != 0)
                {
                    columnList += ", ";
                }
                columnList += columns[i];
            }
        }

        if (!ValidateIdentifier(table))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return QueryWithReport("select " + columnList + " from " + table + pagination + ";");
    }

    QueryResult Connection::SelectSafe(const std::string& columns, const std::string& table, const QueryPage& page)
    {
        QueryResult result;
        if (!ValidateIdentifierList(columns, true) || !ValidateIdentifier(table))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return QueryWithReport("select " + columns + " from " + table + pagination + ";");
    }

    QueryResult Connection::SelectWhere(const std::string& columns, const std::string& tables,
                                        const std::string& where, const QueryPage& page)
    {
        QueryResult result;
        if (!CheckRawQueryEnabled(result, "SelectWhere"))
        {
            return result;
        }
        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return QueryWithReport("select " + columns + " from " + tables + " where " + where + pagination + ";");
    }

    QueryResult Connection::SelectWhere(const std::string& columns, const std::string& tables,
                                        const std::vector<DbCondition>& conditions, const QueryPage& page)
    {
        QueryResult result;
        const std::string sql = BuildSelectWhereSql(columns, tables, conditions, page, result);
        if (sql.empty())
        {
            return result;
        }
        return QueryWithReport(sql);
    }

    QueryResult Connection::SelectLike(const std::string& columns, const std::string& tables,
                                       const std::string& where, const std::string& value, const QueryPage& page)
    {
        QueryResult result;
        if (!CheckRawQueryEnabled(result, "SelectLike"))
        {
            return result;
        }
        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return QueryWithReport("select " + columns + " from " + tables + " where " + where + " like " + value +
                               pagination + ";");
    }

    QueryResult Connection::SelectLike(const std::string& columns, const std::string& tables,
                                       const DbCondition& condition, const QueryPage& page)
    {
        QueryResult result;
        if (condition.op != DbCompareOp::Like)
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "SelectLike 条件运算符必须为 LIKE";
            return result;
        }
        if (!ValidateIdentifier(tables) || !ValidateIdentifierList(columns, true))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string where;
        const DbResult conditionStatus = BuildConditionsSql(std::vector<DbCondition>{condition}, where);
        if (conditionStatus != DbResult::Success)
        {
            result.status =
                conditionStatus == DbResult::InvalidParam ? QueryStatus::InvalidParam : QueryStatus::Failed;
            result.error = "查询条件校验失败";
            return result;
        }

        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return QueryWithReport("select " + columns + " from " + tables + " where " + where + pagination + ";");
    }

    void Connection::SetRawQueryEnabled(bool enabled) noexcept
    {
        rawQueryEnabled_ = enabled;
    }

    bool Connection::IsRawQueryEnabled() const noexcept
    {
        return rawQueryEnabled_;
    }

    void Connection::SetForcePaginationEnabled(bool enabled) noexcept
    {
        forcePaginationEnabled_ = enabled;
    }

    bool Connection::IsForcePaginationEnabled() const noexcept
    {
        return forcePaginationEnabled_;
    }

    DbResult Connection::Insert(const std::string& table, const std::vector<DbFieldValue>& fields)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!ValidateIdentifier(table) || fields.empty())
        {
            return DbResult::InvalidParam;
        }

        std::string columns;
        std::string values;
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            const DbFieldValue& field = fields[i];
            if (!ValidateIdentifier(field.column) || !IsValidValue(field.value))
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

        std::string validationError;
        if (const QueryTable* structure = FindTableStructure(table))
        {
            if (!ValidateTableFields(*structure, fields, &validationError))
            {
                Utils::Out::Release::outErr("Insert 参数校验失败：" + validationError);
                return DbResult::InvalidParam;
            }
        }

        return ToDbResult(
            ExecuteNoReturn("insert into " + table + " (" + columns + ") values (" + values + ");", table));
    }

    DbResult Connection::Update(const std::string& table, const std::vector<DbFieldValue>& fields,
                                const std::vector<DbCondition>& conditions)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!ValidateIdentifier(table) || fields.empty())
        {
            return DbResult::InvalidParam;
        }

        std::string assignments;
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            const DbFieldValue& field = fields[i];
            if (!ValidateIdentifier(field.column) || !IsValidValue(field.value))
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
        const DbResult conditionStatus = BuildConditionsSql(conditions, where);
        if (conditionStatus != DbResult::Success)
        {
            return conditionStatus;
        }

        std::string validationError;
        if (const QueryTable* structure = FindTableStructure(table))
        {
            if (!ValidateTableFields(*structure, fields, &validationError))
            {
                Utils::Out::Release::outErr("Update 参数校验失败：" + validationError);
                return DbResult::InvalidParam;
            }
            if (!ValidateTableConditions(*structure, conditions, &validationError))
            {
                Utils::Out::Release::outErr("Update 条件校验失败：" + validationError);
                return DbResult::InvalidParam;
            }
        }

        return ToDbResult(ExecuteNoReturn("update " + table + " set " + assignments + " where " + where, table));
    }

    DbResult Connection::Delete(const std::string& table)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!ValidateIdentifier(table))
        {
            return DbResult::InvalidParam;
        }

        return ToDbResult(ExecuteNoReturn("delete from " + table, table));
    }

    DbResult Connection::DeleteWhere(const std::string& table, const std::vector<DbCondition>& conditions)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!ValidateIdentifier(table))
        {
            return DbResult::InvalidParam;
        }

        std::string where;
        const DbResult conditionStatus = BuildConditionsSql(conditions, where);
        if (conditionStatus != DbResult::Success)
        {
            return conditionStatus;
        }

        std::string validationError;
        if (const QueryTable* structure = FindTableStructure(table))
        {
            if (!ValidateTableConditions(*structure, conditions, &validationError))
            {
                Utils::Out::Release::outErr("DeleteWhere 条件校验失败：" + validationError);
                return DbResult::InvalidParam;
            }
        }

        return ToDbResult(ExecuteNoReturn("delete from " + table + " where " + where, table));
    }

    DbResult Connection::Create(const std::string& table, const std::string& definition)
    {
        if (!ValidateIdentifier(table) || !ValidateDDLFragment(definition))
        {
            return DbResult::InvalidParam;
        }

        return ExecuteDDL("create table " + table + " (" + definition + ");");
    }

    DbResult Connection::Alter(const std::string& table, const std::string& action)
    {
        if (!ValidateIdentifier(table) || !ValidateDDLFragment(action))
        {
            return DbResult::InvalidParam;
        }

        return ExecuteDDL("alter table " + table + " " + action + ";");
    }

    DbResult Connection::Drop(const std::string& table)
    {
        if (!ValidateIdentifier(table))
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

        if (!ValidateDDLStatement(sql))
        {
            return DbResult::InvalidParam;
        }

        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }

        const DbResult result = ToDbResult(QueryNoReturn(sql));
        if (result == DbResult::Success)
        {
            RefreshTableStructures();
        }
        return result;
    }

    void Connection::SetDDLEnabled(bool enabled) noexcept
    {
        ddlEnabled_ = enabled;
    }

    bool Connection::IsDDLEnabled() const noexcept
    {
        return ddlEnabled_;
    }

    long long Connection::GetIdleSeconds() const noexcept
    {
        return static_cast<long long>(Utils::Time::computeTime(LastUsedTime));
    }

    void Connection::SetUpdateLastTime() noexcept
    {
        LastUsedTime = Utils::Time::nowTime();
    }
} // namespace Sql
