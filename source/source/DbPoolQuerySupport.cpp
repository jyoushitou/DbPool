/// @file        source/source/DbPoolQuerySupport.cpp
/// @brief       连接池查询执行、主键条件与 SQL 表名解析辅助实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "DbPoolQuerySupport.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace Sql::Detail
{
    /// @brief 读取表结构并提取主键列
    bool LoadTableKeyInfo(Connection& connection, const std::string& table, TableKeyInfo& info,
                          std::string& error)
    {
        const QueryTable* structure = nullptr;
        const auto findTable = [&connection, &table]() -> const QueryTable*
        {
            const QueryTableMap& structures = connection.GetTableStructures();
            const auto it = structures.find(table);
            return it == structures.end() ? nullptr : &it->second;
        };
        structure = findTable();
        if (structure == nullptr)
        {
            connection.RefreshTableStructures();
            structure = findTable();
        }
        if (structure == nullptr)
        {
            error = "表结构不存在：" + table;
            return false;
        }

        info.table = *structure;
        info.primaryKeyColumns.clear();
        if (info.table.columns.size() != info.table.constraints.size())
        {
            error = "表结构约束信息不完整：" + table;
            return false;
        }
        for (std::size_t i = 0; i < info.table.columns.size(); ++i)
        {
            if (info.table.constraints[i].primaryKey)
            {
                info.primaryKeyColumns.push_back(info.table.columns[i]);
            }
        }
        if (info.primaryKeyColumns.empty())
        {
            error = "表没有主键，无法使用缓存读取：" + table;
            return false;
        }
        return true;
    }

    /// @brief 校验主键参数并生成按主键列顺序排列的键值及等值条件
    bool BuildPrimaryKeyInput(const TableKeyInfo& info, const std::vector<DbFieldValue>& primaryKey,
                              std::vector<DbValue>& values, std::vector<DbCondition>& conditions,
                              std::string& error)
    {
        values.clear();
        conditions.clear();
        if (primaryKey.size() != info.primaryKeyColumns.size())
        {
            error = "主键字段数量不匹配";
            return false;
        }

        std::unordered_map<std::string, DbValue> input;
        input.reserve(primaryKey.size());
        for (const DbFieldValue& field : primaryKey)
        {
            if (!input.emplace(field.column, field.value).second)
            {
                error = "主键字段重复：" + field.column;
                return false;
            }
        }

        for (const std::string& column : info.primaryKeyColumns)
        {
            const auto it = input.find(column);
            if (it == input.end())
            {
                error = "缺少主键字段：" + column;
                return false;
            }
            if (!it->second.has_value())
            {
                error = "主键值不能为空：" + column;
                return false;
            }
            values.push_back(it->second);
            conditions.push_back(DbCondition{column, DbCompareOp::Equal, it->second});
        }
        return true;
    }

    QueryResult MakeQueryError(QueryStatus status, const std::string& error)
    {
        QueryResult result;
        result.status = status;
        result.error = error;
        return result;
    }

    /// @brief 判断 SQL 是否是以 SELECT 开头的结果集查询（忽略前导空白）
    bool IsSelectStatement(const std::string& sql)
    {
        std::size_t pos = 0;
        while (pos < sql.size() && std::isspace(static_cast<unsigned char>(sql[pos])))
        {
            ++pos;
        }
        static constexpr char keyword[] = "select";
        constexpr std::size_t keywordLength = 6;
        if (sql.size() - pos < keywordLength)
        {
            return false;
        }
        for (std::size_t i = 0; i < keywordLength; ++i)
        {
            if (std::tolower(static_cast<unsigned char>(sql[pos + i])) != keyword[i])
            {
                return false;
            }
        }
        const std::size_t next = pos + keywordLength;
        if (next == sql.size())
        {
            return false;
        }
        const unsigned char following = static_cast<unsigned char>(sql[next]);
        return std::isspace(following) || following == '*' || following == '(';
    }

    namespace
    {
        /// @brief SQL 空白字符
        bool IsSqlSpace(char c)
        {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
        }

        /// @brief 跳过 SQL 空白与注释（支持嵌套块注释）
        std::size_t SkipSqlTrivia(const std::string& sql, std::size_t pos)
        {
            while (pos < sql.size())
            {
                if (IsSqlSpace(sql[pos]))
                {
                    ++pos;
                    continue;
                }
                if (sql[pos] == '-' && pos + 1 < sql.size() && sql[pos + 1] == '-')
                {
                    pos += 2;
                    while (pos < sql.size() && sql[pos] != '\n' && sql[pos] != '\r')
                    {
                        ++pos;
                    }
                    continue;
                }
                if (sql[pos] == '/' && pos + 1 < sql.size() && sql[pos + 1] == '*')
                {
                    pos += 2;
                    std::size_t depth = 1;
                    while (pos < sql.size() && depth > 0)
                    {
                        if (sql[pos] == '/' && pos + 1 < sql.size() && sql[pos + 1] == '*')
                        {
                            ++depth;
                            pos += 2;
                        }
                        else if (sql[pos] == '*' && pos + 1 < sql.size() && sql[pos + 1] == '/')
                        {
                            --depth;
                            pos += 2;
                        }
                        else
                        {
                            ++pos;
                        }
                    }
                    continue;
                }
                break;
            }
            return pos;
        }

        bool IsSqlNameStart(char c)
        {
            const unsigned char value = static_cast<unsigned char>(c);
            return std::isalpha(value) != 0 || value == '_' || value == '#' || value >= 0x80;
        }

        bool IsSqlNamePart(char c)
        {
            const unsigned char value = static_cast<unsigned char>(c);
            return std::isalnum(value) != 0 || value == '_' || value == '$' || value == '#' || value >= 0x80;
        }

        /// @brief 读取一个未加引号的 SQL 单词
        bool ReadSqlWord(const std::string& sql, std::size_t& pos, std::string& word)
        {
            const std::size_t start = SkipSqlTrivia(sql, pos);
            if (start >= sql.size() || !IsSqlNameStart(sql[start]))
            {
                return false;
            }
            std::size_t cursor = start + 1;
            while (cursor < sql.size() && IsSqlNamePart(sql[cursor]))
            {
                ++cursor;
            }
            word.assign(sql, start, cursor - start);
            pos = cursor;
            return true;
        }

        char LowerAscii(char c)
        {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        }

        bool SqlWordEquals(const std::string& word, const char* expected)
        {
            std::size_t i = 0;
            for (; expected[i] != '\0'; ++i)
            {
                if (i >= word.size() || LowerAscii(word[i]) != expected[i])
                {
                    return false;
                }
            }
            return i == word.size();
        }

        /// @brief 跳过单引号、双引号、反引号或方括号包围的内容
        void SkipSqlQuoted(const std::string& sql, std::size_t& pos)
        {
            const char opener = sql[pos];
            const char closer = opener == '[' ? ']' : opener;
            std::size_t cursor = pos + 1;
            while (cursor < sql.size())
            {
                if (sql[cursor] == closer)
                {
                    if (cursor + 1 < sql.size() && sql[cursor + 1] == closer)
                    {
                        cursor += 2;
                        continue;
                    }
                    pos = cursor + 1;
                    return;
                }
                ++cursor;
            }
            pos = sql.size();
        }

        /// @brief 跳过一对括号及其内容
        bool SkipSqlParenthesized(const std::string& sql, std::size_t& pos)
        {
            std::size_t cursor = SkipSqlTrivia(sql, pos);
            if (cursor >= sql.size() || sql[cursor] != '(')
            {
                return false;
            }
            std::size_t depth = 0;
            while (cursor < sql.size())
            {
                const char c = sql[cursor];
                if ((c == '-' && cursor + 1 < sql.size() && sql[cursor + 1] == '-') ||
                    (c == '/' && cursor + 1 < sql.size() && sql[cursor + 1] == '*'))
                {
                    cursor = SkipSqlTrivia(sql, cursor);
                    continue;
                }
                if (c == '\'' || c == '"' || c == '`' || c == '[')
                {
                    SkipSqlQuoted(sql, cursor);
                    continue;
                }
                if (c == '(')
                {
                    ++depth;
                    ++cursor;
                    continue;
                }
                if (c == ')')
                {
                    --depth;
                    ++cursor;
                    if (depth == 0)
                    {
                        pos = cursor;
                        return true;
                    }
                    continue;
                }
                ++cursor;
            }
            return false;
        }

        /// @brief 跳过 SQL Server 的 TOP (...) [PERCENT] 修饰
        bool SkipSqlTopModifier(const std::string& sql, std::size_t& pos)
        {
            std::size_t cursor = pos;
            std::string word;
            if (!ReadSqlWord(sql, cursor, word) || !SqlWordEquals(word, "top"))
            {
                return false;
            }
            if (!SkipSqlParenthesized(sql, cursor))
            {
                return false;
            }
            std::size_t percentEnd = SkipSqlTrivia(sql, cursor);
            if (ReadSqlWord(sql, percentEnd, word) && SqlWordEquals(word, "percent"))
            {
                cursor = percentEnd;
            }
            pos = cursor;
            return true;
        }

        /// @brief 读取一个可能带引号、schema 前缀的表名
        bool ReadSqlTablePart(const std::string& sql, std::size_t& pos, std::string& part)
        {
            const std::size_t start = SkipSqlTrivia(sql, pos);
            if (start >= sql.size())
            {
                return false;
            }
            const char opener = sql[start];
            if (opener == '"' || opener == '`' || opener == '[')
            {
                const char closer = opener == '[' ? ']' : opener;
                std::size_t cursor = start + 1;
                part.clear();
                while (cursor < sql.size())
                {
                    if (sql[cursor] == closer)
                    {
                        if (cursor + 1 < sql.size() && sql[cursor + 1] == closer)
                        {
                            part.push_back(closer);
                            cursor += 2;
                            continue;
                        }
                        pos = cursor + 1;
                        return true;
                    }
                    part.push_back(sql[cursor]);
                    ++cursor;
                }
                return false;
            }
            if (!IsSqlNameStart(opener))
            {
                return false;
            }
            std::size_t cursor = start + 1;
            while (cursor < sql.size() && IsSqlNamePart(sql[cursor]))
            {
                ++cursor;
            }
            part.assign(sql, start, cursor - start);
            pos = cursor;
            return true;
        }

        bool ReadSqlTableName(const std::string& sql, std::size_t& pos, std::string& table)
        {
            std::size_t cursor = pos;
            std::string part;
            if (!ReadSqlTablePart(sql, cursor, part))
            {
                return false;
            }
            std::string name = part;
            while (true)
            {
                const std::size_t dot = SkipSqlTrivia(sql, cursor);
                if (dot >= sql.size() || sql[dot] != '.')
                {
                    break;
                }
                std::size_t next = dot + 1;
                if (!ReadSqlTablePart(sql, next, part))
                {
                    return false;
                }
                name += '.';
                name += part;
                cursor = next;
            }
            table = std::move(name);
            pos = cursor;
            return true;
        }

        /// @brief 在指定位置查找括号外出现的关键字
        bool FindTopLevelWord(const std::string& sql, std::size_t start, const char* keyword,
                              std::size_t& wordStart, std::size_t& afterWord)
        {
            std::size_t pos = start;
            std::size_t parenDepth = 0;
            while (pos < sql.size())
            {
                const char c = sql[pos];
                if ((c == '-' && pos + 1 < sql.size() && sql[pos + 1] == '-') ||
                    (c == '/' && pos + 1 < sql.size() && sql[pos + 1] == '*'))
                {
                    pos = SkipSqlTrivia(sql, pos);
                    continue;
                }
                if (c == '\'' || c == '"' || c == '`' || c == '[')
                {
                    SkipSqlQuoted(sql, pos);
                    continue;
                }
                if (c == '(')
                {
                    ++parenDepth;
                    ++pos;
                    continue;
                }
                if (c == ')')
                {
                    if (parenDepth > 0)
                    {
                        --parenDepth;
                    }
                    ++pos;
                    continue;
                }
                if (parenDepth == 0 && IsSqlNameStart(c))
                {
                    std::size_t cursor = pos;
                    std::string word;
                    if (ReadSqlWord(sql, cursor, word))
                    {
                        if (SqlWordEquals(word, keyword))
                        {
                            wordStart = pos;
                            afterWord = cursor;
                            return true;
                        }
                        pos = cursor;
                        continue;
                    }
                }
                ++pos;
            }
            return false;
        }

        bool HasTopLevelWord(const std::string& sql, std::size_t start, const char* keyword)
        {
            std::size_t wordStart = 0;
            std::size_t afterWord = 0;
            return FindTopLevelWord(sql, start, keyword, wordStart, afterWord);
        }

        /// @brief 判断是否存在分号后的后续 SQL
        bool HasMultipleStatements(const std::string& sql)
        {
            std::size_t pos = 0;
            std::size_t parenDepth = 0;
            while (pos < sql.size())
            {
                const char c = sql[pos];
                if ((c == '-' && pos + 1 < sql.size() && sql[pos + 1] == '-') ||
                    (c == '/' && pos + 1 < sql.size() && sql[pos + 1] == '*'))
                {
                    pos = SkipSqlTrivia(sql, pos);
                    continue;
                }
                if (c == '\'' || c == '"' || c == '`' || c == '[')
                {
                    SkipSqlQuoted(sql, pos);
                    continue;
                }
                if (c == '(')
                {
                    ++parenDepth;
                    ++pos;
                    continue;
                }
                if (c == ')')
                {
                    if (parenDepth > 0)
                    {
                        --parenDepth;
                    }
                    ++pos;
                    continue;
                }
                if (c == ';' && parenDepth == 0)
                {
                    return SkipSqlTrivia(sql, pos + 1) < sql.size();
                }
                ++pos;
            }
            return false;
        }

    } // namespace

    /// @brief 解析常见单表写入语句的目标表；复杂或无法识别的语句返回 false
    bool ExtractModifiedTable(const std::string& sql, std::string& table)
    {
        table.clear();
        if (HasMultipleStatements(sql))
        {
            return false;
        }

        std::size_t pos = 0;
        std::string keyword;
        if (!ReadSqlWord(sql, pos, keyword))
        {
            return false;
        }
        if (SqlWordEquals(keyword, "with"))
        {
            static const char* const candidates[] = {"insert", "replace", "update", "delete",
                                                     "merge",  "truncate", "select"};
            std::size_t bestStart = sql.size();
            std::size_t bestAfter = 0;
            std::string bestKeyword;
            for (const char* candidate : candidates)
            {
                std::size_t wordStart = 0;
                std::size_t afterWord = 0;
                if (FindTopLevelWord(sql, pos, candidate, wordStart, afterWord) && wordStart < bestStart)
                {
                    bestStart = wordStart;
                    bestAfter = afterWord;
                    bestKeyword = candidate;
                }
            }
            if (bestKeyword.empty() || bestKeyword == "select")
            {
                return false;
            }
            keyword = std::move(bestKeyword);
            pos = bestAfter;
        }

        if (SqlWordEquals(keyword, "insert") || SqlWordEquals(keyword, "replace"))
        {
            std::size_t cursor = pos;
            while (true)
            {
                const std::size_t tokenStart = SkipSqlTrivia(sql, cursor);
                std::size_t next = tokenStart;
                std::string word;
                if (!ReadSqlWord(sql, next, word))
                {
                    cursor = tokenStart;
                    break;
                }
                if (SqlWordEquals(word, "or"))
                {
                    cursor = next;
                    if (!ReadSqlWord(sql, cursor, word))
                    {
                        return false;
                    }
                    continue;
                }
                if (SqlWordEquals(word, "top"))
                {
                    std::size_t topCursor = tokenStart;
                    if (!SkipSqlTopModifier(sql, topCursor))
                    {
                        return false;
                    }
                    cursor = topCursor;
                    continue;
                }
                if (SqlWordEquals(word, "low_priority") || SqlWordEquals(word, "delayed") ||
                    SqlWordEquals(word, "high_priority") || SqlWordEquals(word, "ignore") ||
                    SqlWordEquals(word, "overwrite"))
                {
                    cursor = next;
                    continue;
                }
                if (SqlWordEquals(word, "into") || SqlWordEquals(word, "table"))
                {
                    cursor = next;
                    break;
                }
                cursor = tokenStart;
                break;
            }
            return ReadSqlTableName(sql, cursor, table);
        }

        if (SqlWordEquals(keyword, "update"))
        {
            std::size_t cursor = pos;
            while (true)
            {
                const std::size_t tokenStart = SkipSqlTrivia(sql, cursor);
                std::size_t next = tokenStart;
                std::string word;
                if (!ReadSqlWord(sql, next, word))
                {
                    cursor = tokenStart;
                    break;
                }
                if (SqlWordEquals(word, "or"))
                {
                    cursor = next;
                    if (!ReadSqlWord(sql, cursor, word))
                    {
                        return false;
                    }
                    continue;
                }
                if (SqlWordEquals(word, "top"))
                {
                    std::size_t topCursor = tokenStart;
                    if (!SkipSqlTopModifier(sql, topCursor))
                    {
                        return false;
                    }
                    cursor = topCursor;
                    continue;
                }
                if (SqlWordEquals(word, "low_priority") || SqlWordEquals(word, "ignore") ||
                    SqlWordEquals(word, "only"))
                {
                    cursor = next;
                    continue;
                }
                cursor = tokenStart;
                break;
            }
            if (!ReadSqlTableName(sql, cursor, table))
            {
                return false;
            }
            if (HasTopLevelWord(sql, cursor, "join") || HasTopLevelWord(sql, cursor, "from"))
            {
                table.clear();
                return false;
            }
            return true;
        }

        if (SqlWordEquals(keyword, "delete"))
        {
            std::size_t cursor = pos;
            while (true)
            {
                const std::size_t tokenStart = SkipSqlTrivia(sql, cursor);
                std::size_t next = tokenStart;
                std::string word;
                if (!ReadSqlWord(sql, next, word))
                {
                    cursor = tokenStart;
                    break;
                }
                if (SqlWordEquals(word, "top"))
                {
                    std::size_t topCursor = tokenStart;
                    if (!SkipSqlTopModifier(sql, topCursor))
                    {
                        return false;
                    }
                    cursor = topCursor;
                    continue;
                }
                if (SqlWordEquals(word, "low_priority") || SqlWordEquals(word, "quick") ||
                    SqlWordEquals(word, "ignore") || SqlWordEquals(word, "only") ||
                    SqlWordEquals(word, "from"))
                {
                    cursor = next;
                    continue;
                }
                cursor = tokenStart;
                break;
            }
            if (!ReadSqlTableName(sql, cursor, table))
            {
                return false;
            }
            if (HasTopLevelWord(sql, cursor, "join") || HasTopLevelWord(sql, cursor, "using") ||
                HasTopLevelWord(sql, cursor, "from"))
            {
                table.clear();
                return false;
            }
            return true;
        }

        if (SqlWordEquals(keyword, "truncate"))
        {
            std::size_t cursor = pos;
            while (true)
            {
                const std::size_t tokenStart = SkipSqlTrivia(sql, cursor);
                std::size_t next = tokenStart;
                std::string word;
                if (!ReadSqlWord(sql, next, word))
                {
                    cursor = tokenStart;
                    break;
                }
                if (SqlWordEquals(word, "table") || SqlWordEquals(word, "only"))
                {
                    cursor = next;
                    continue;
                }
                cursor = tokenStart;
                break;
            }
            return ReadSqlTableName(sql, cursor, table);
        }

        if (SqlWordEquals(keyword, "merge"))
        {
            std::size_t cursor = pos;
            std::size_t afterInto = cursor;
            std::string word;
            if (ReadSqlWord(sql, afterInto, word) && SqlWordEquals(word, "into"))
            {
                cursor = afterInto;
            }
            return ReadSqlTableName(sql, cursor, table);
        }

        return false;
    }

} // namespace Sql::Detail
