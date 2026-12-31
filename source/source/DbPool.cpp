/// @file        source/source/DbPool.cpp
/// @brief       通用数据库连接池实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "DbPool.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <list>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Utils.h"

namespace Sql
{
    /// @brief 连接池统一缓存（SELECT 结果按行保存）、修改频率统计与 LRU 状态
    struct DbPool::CacheState
    {
        using Clock = std::chrono::steady_clock;

        struct CachedQueryRow
        {
            QueryRow row;
            Clock::time_point lastUsed;
        };

        struct CachedQuery
        {
            QueryResult header;
            std::vector<CachedQueryRow> rows;
            std::list<std::string>::iterator lru;
            Clock::time_point lastUsed;
        };

        struct ModificationBucket
        {
            Clock::time_point time;
            std::size_t count = 0;
        };

        struct ModificationRecord
        {
            std::deque<ModificationBucket> buckets;
            Clock::time_point lastModification{};
        };

        DbPoolCacheConfig config_;
        std::mutex mutex_;
        std::unordered_map<std::string, CachedQuery> queryCache_;
        std::list<std::string> queryLru_;
        std::size_t cachedRowCount_ = 0;
        std::unordered_map<std::string, ModificationRecord> modifications_;
        std::unordered_set<std::string> hotTables_;

        /// @brief 应用配置并清空缓存与统计
        void Configure(const DbPoolCacheConfig& config)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            config_ = config;
            ClearCacheEntriesLocked();
            modifications_.clear();
            hotTables_.clear();
        }

        /// @brief 尝试命中统一缓存；未启用或不存在时返回 false
        bool GetQuery(const std::string& sql, QueryResult& result)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!config_.enabled)
            {
                return false;
            }
            return GetQueryLocked(sql, result);
        }

        /// @brief 将 SELECT 结果按行写入统一缓存
        void PutQuery(const std::string& sql, QueryResult result)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            PutQueryLocked(sql, std::move(result));
        }

        /// @brief 仅当表为当前热点表时，尝试命中其 SELECT 语句缓存
        bool GetHotTableQuery(const std::string& table, const std::string& sql, QueryResult& result)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!config_.enabled)
            {
                return false;
            }
            RefreshHotTablesLocked();
            if (hotTables_.find(table) == hotTables_.end())
            {
                return false;
            }
            return GetQueryLocked(sql, result);
        }

        /// @brief 仅当表为当前热点表时，将其 SELECT 结果写入统一缓存
        void PutHotTableQuery(const std::string& table, const std::string& sql, QueryResult result)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!config_.enabled)
            {
                return;
            }
            RefreshHotTablesLocked();
            if (hotTables_.find(table) == hotTables_.end())
            {
                return;
            }
            PutQueryLocked(sql, std::move(result));
        }

        /// @brief 成功写入后清空统一缓存并记录一次最近修改
        void OnTableModified(const std::string& table)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!config_.enabled)
            {
                return;
            }
            ClearCacheEntriesLocked();
            if (!table.empty())
            {
                RecordModificationLocked(table, Clock::now());
            }
            RefreshHotTablesLocked();
        }

        /// @brief 清空统一缓存数据（保留修改频率统计）
        void InvalidateTable(const std::string&)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ClearCacheEntriesLocked();
        }

        /// @brief 清空统一缓存数据但保留修改频率统计
        void InvalidateAllData()
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ClearCacheEntriesLocked();
            hotTables_.clear();
        }

        /// @brief 清空统一缓存与修改频率统计
        void Clear()
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ClearCacheEntriesLocked();
            modifications_.clear();
            hotTables_.clear();
        }

    private:
        static std::size_t EntryRowWeight(const CachedQuery& entry)
        {
            return entry.rows.empty() ? 1 : entry.rows.size();
        }

        /// @brief 在已持有 mutex_ 时记录一次表修改并合并同一秒内的次数
        void RecordModificationLocked(const std::string& table, const Clock::time_point& now)
        {
            ModificationRecord& record = modifications_[table];
            record.lastModification = now;
            if (record.buckets.empty() || now - record.buckets.back().time >= std::chrono::seconds(1))
            {
                record.buckets.push_back(ModificationBucket{now, 1});
            }
            else
            {
                ++record.buckets.back().count;
            }
        }

        bool IsQueryEntryValid(const CachedQuery& entry, const Clock::time_point& now) const
        {
            const auto ttl = std::chrono::seconds(config_.cacheTtlSeconds);
            if (now - entry.lastUsed >= ttl)
            {
                return false;
            }
            for (const CachedQueryRow& row : entry.rows)
            {
                if (now - row.lastUsed >= ttl)
                {
                    return false;
                }
            }
            return true;
        }

        bool GetQueryLocked(const std::string& sql, QueryResult& result)
        {
            const Clock::time_point now = Clock::now();
            const auto it = queryCache_.find(sql);
            if (it == queryCache_.end())
            {
                return false;
            }
            CachedQuery& entry = it->second;
            if (!IsQueryEntryValid(entry, now))
            {
                EraseEntryLocked(it);
                return false;
            }
            entry.lastUsed = now;
            for (CachedQueryRow& row : entry.rows)
            {
                row.lastUsed = now;
            }
            if (entry.lru != queryLru_.begin())
            {
                queryLru_.splice(queryLru_.begin(), queryLru_, entry.lru);
            }
            result = entry.header;
            result.data.rows.clear();
            result.data.rows.reserve(entry.rows.size());
            for (const CachedQueryRow& row : entry.rows)
            {
                result.data.rows.push_back(row.row);
            }
            return true;
        }

        void PutQueryLocked(const std::string& sql, QueryResult result)
        {
            if (!config_.enabled || config_.maxCachedRows == 0)
            {
                return;
            }
            const Clock::time_point now = Clock::now();
            PurgeExpiredQueriesLocked(now);

            const auto existing = queryCache_.find(sql);
            if (existing != queryCache_.end())
            {
                EraseEntryLocked(existing);
            }

            const std::size_t weight = result.data.rows.empty() ? 1 : result.data.rows.size();
            if (weight > config_.maxCachedRows)
            {
                return;
            }

            CachedQuery entry;
            entry.header = result;
            entry.header.data.rows.clear();
            entry.rows.reserve(result.data.rows.size());
            for (const QueryRow& row : result.data.rows)
            {
                entry.rows.push_back(CachedQueryRow{row, now});
            }
            entry.lastUsed = now;

            while (cachedRowCount_ + weight > config_.maxCachedRows && !queryLru_.empty())
            {
                const auto evicted = queryCache_.find(queryLru_.back());
                if (evicted != queryCache_.end())
                {
                    EraseEntryLocked(evicted);
                }
                else
                {
                    queryLru_.pop_back();
                }
            }
            if (cachedRowCount_ + weight > config_.maxCachedRows)
            {
                return;
            }

            queryLru_.push_front(sql);
            entry.lru = queryLru_.begin();
            queryCache_.emplace(sql, std::move(entry));
            cachedRowCount_ += weight;
        }

        void EraseEntryLocked(std::unordered_map<std::string, CachedQuery>::iterator it)
        {
            cachedRowCount_ -= EntryRowWeight(it->second);
            queryLru_.erase(it->second.lru);
            queryCache_.erase(it);
        }

        void PurgeExpiredQueriesLocked(const Clock::time_point& now)
        {
            for (auto it = queryCache_.begin(); it != queryCache_.end();)
            {
                if (!IsQueryEntryValid(it->second, now))
                {
                    const auto expired = it++;
                    EraseEntryLocked(expired);
                }
                else
                {
                    ++it;
                }
            }
        }

        void ClearCacheEntriesLocked()
        {
            queryCache_.clear();
            queryLru_.clear();
            cachedRowCount_ = 0;
        }

        /// @brief 按滑动时间窗更新热点表集合
        void RefreshHotTablesLocked()
        {
            const Clock::time_point now = Clock::now();
            const auto window = std::chrono::seconds(config_.hotWindowSeconds);

            struct TableHeat
            {
                std::string table;
                std::size_t count = 0;
                Clock::time_point lastModification{};
            };
            std::vector<TableHeat> ranking;
            for (auto it = modifications_.begin(); it != modifications_.end();)
            {
                ModificationRecord& record = it->second;
                while (!record.buckets.empty() && now - record.buckets.front().time >= window)
                {
                    record.buckets.pop_front();
                }
                if (record.buckets.empty())
                {
                    it = modifications_.erase(it);
                    continue;
                }

                std::size_t count = 0;
                for (const ModificationBucket& bucket : record.buckets)
                {
                    count += bucket.count;
                }
                ranking.push_back(TableHeat{it->first, count, record.lastModification});
                ++it;
            }

            std::sort(ranking.begin(), ranking.end(), [](const TableHeat& left, const TableHeat& right)
                      {
                          if (left.count != right.count)
                          {
                              return left.count > right.count;
                          }
                          if (left.lastModification != right.lastModification)
                          {
                              return left.lastModification > right.lastModification;
                          }
                          return left.table < right.table;
                      });
            if (ranking.size() > config_.hotTableCount)
            {
                ranking.resize(config_.hotTableCount);
            }

            hotTables_.clear();
            hotTables_.reserve(ranking.size());
            for (const TableHeat& heat : ranking)
            {
                hotTables_.insert(heat.table);
            }
        }
    };

    namespace
    {
        /// @brief 自动归还借出连接的 RAII 守卫
        class ConnectionLease
        {
        public:
            ConnectionLease(DbPool& pool, std::shared_ptr<Connection> connection)
                : pool_(pool), connection_(std::move(connection))
            {
            }

            ~ConnectionLease()
            {
                if (connection_)
                {
                    pool_.ReConnection(std::move(connection_));
                }
            }

            Connection* operator->() const noexcept
            {
                return connection_.get();
            }

            Connection& operator*() const noexcept
            {
                return *connection_;
            }

            ConnectionLease(const ConnectionLease&) = delete;
            ConnectionLease& operator=(const ConnectionLease&) = delete;

        private:
            DbPool& pool_;
            std::shared_ptr<Connection> connection_;
        };

        struct TableKeyInfo
        {
            QueryTable table;
            std::vector<std::string> primaryKeyColumns;
        };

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
    } // namespace

    /// @brief 构造连接池单例及其内部缓存状态
    DbPool::DbPool() : cacheState_(std::make_unique<CacheState>())
    {
    }

    /// @brief 首次调用时构造连接池单例（C++11 局部静态初始化线程安全）
    DbPool& DbPool::Instance()
    {
        static DbPool instance;
        return instance;
    }

    /// @brief 析构时停止监控，并在锁外关闭空闲连接及仍存活的借出连接
    DbPool::~DbPool()
    {
        StopBackup();
        StopMonitor();
        if (monitorThread_.joinable())
        {
            monitorThread_.join();
        }
        // 在锁内只收集连接，锁外执行 Close，避免在持锁期间调用可能较慢的后端关闭逻辑
        std::vector<std::shared_ptr<Connection>> closing;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            bool hadBorrowed = false;
            closing = TakeConnectionsLocked(hadBorrowed);
            while (!waitQueue_.empty())
            {
                waitQueue_.pop();
            }
        }

        for (const std::shared_ptr<Connection>& conn : closing)
        {
            if (conn)
            {
                conn->ownerPool_ = nullptr;
                conn->Close();
            }
        }
    }

    /// @brief 校验配置并预创建连接，成功后保存连接池配置、后端配置副本和创建函数，并启动监控线程
    DbPoolResult DbPool::initImpl(const DbPoolConfig& poolConfig, std::any connectionConfig,
                                  ConnectionCreator creator)
    {
        // 模板 init 一定会传入连接创建函数，这里防御空函数调用
        if (!creator)
        {
            Utils::Out::Release::outErr("连接池初始化失败：连接创建函数为空");
            return DbPoolResult::InvalidParam;
        }

        if (poolConfig.initSize < 0 || poolConfig.maxSize <= 0 ||
            poolConfig.initSize > poolConfig.maxSize || poolConfig.idleTimeoutSeconds < 0)
        {
            Utils::Out::Release::outErr("连接池配置非法：initSize/maxSize/idleTimeoutSeconds");
            return DbPoolResult::InvalidParam;
        }
        if (poolConfig.backup.enabled && poolConfig.backup.intervalSeconds == 0)
        {
            Utils::Out::Release::outErr("连接池配置非法：备份间隔必须大于 0");
            return DbPoolResult::InvalidParam;
        }
        if (poolConfig.cache.enabled &&
            (poolConfig.cache.hotWindowSeconds == 0 || poolConfig.cache.hotTableCount == 0 ||
             poolConfig.cache.maxCachedRows == 0 || poolConfig.cache.cacheTtlSeconds == 0))
        {
            Utils::Out::Release::outErr(
                "连接池配置非法：缓存时间窗、热点表数量、缓存行数和缓存过期时间必须大于 0");
            return DbPoolResult::InvalidParam;
        }

        // shutdown 会 join 监控线程；线程仍可 join 说明连接池正在使用中
        if (monitorThread_.joinable())
        {
            Utils::Out::Release::outErr("连接池已经初始化，请先调用 shutdown()");
            return DbPoolResult::AlreadyInitialized;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            // 清理调用方已释放但尚未归还的失效借出记录，避免阻止重新初始化
            PurgeExpiredConnectionsLocked();
            if (!idleQueue_.empty() || !leasedConnections_.empty())
            {
                Utils::Out::Release::outErr("连接池仍有连接未释放，无法重新初始化");
                return DbPoolResult::AlreadyInitialized;
            }
        }

        // 先在锁外创建全部常驻连接，避免连接耗时操作阻塞其他线程
        std::vector<std::shared_ptr<Connection>> created;
        created.reserve(static_cast<size_t>(poolConfig.initSize));
        for (int i = 0; i < poolConfig.initSize; ++i)
        {
            std::shared_ptr<Connection> conn = creator(false, connectionConfig);
            if (!conn)
            {
                // 单条预创建连接失败时重试一次
                Utils::Out::Release::outErr("创建连接失败，准备重试一次");
                conn = creator(false, connectionConfig);
            }

            if (!conn)
            {
                Utils::Out::Release::outErr("连接池初始化失败");
                return DbPoolResult::Failed;
            }

            conn->ownerPool_ = this;
            created.push_back(std::move(conn));
        }

        // 全部创建成功后再一次性切换连接池状态
        {
            std::lock_guard<std::mutex> lock(mutex_);
            connectionCreator_ = std::move(creator);
            connectionConfig_ = std::move(connectionConfig);
            poolConfig_ = poolConfig;
            cacheState_->Configure(poolConfig.cache);
            for (std::shared_ptr<Connection>& conn : created)
            {
                idleQueue_.push(std::move(conn));
            }
            stop_.store(false);
            shuttingDown_ = false;
        }

        monitorThread_ = std::thread(&DbPool::MonitorLoop, this);
        Utils::Out::Release::outMsg("连接池初始化完成，预创建连接数：" + std::to_string(poolConfig.initSize));
        return DbPoolResult::Success;
    }

    /// @brief 取出空闲连接或创建临时连接，并将连接登记为 weak_ptr 借出记录
    std::shared_ptr<Connection> DbPool::GetConnection()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!connectionCreator_)
        {
            return nullptr;
        }
        // 释放已过期连接的计数名额
        PurgeExpiredConnectionsLocked();

        if (!idleQueue_.empty())
        {
            // 空闲队列强持有的 shared_ptr 移交给调用方，池内改为 weak_ptr 跟踪
            std::shared_ptr<Connection> conn = std::move(idleQueue_.front());
            idleQueue_.pop();
            leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
            return conn;
        }

        // 没有空闲连接且未达到上限时，按初始化时绑定的类型和配置创建临时连接
        if (connectionCreator_ &&
            idleQueue_.size() + leasedConnections_.size() < static_cast<size_t>(poolConfig_.maxSize))
        {
            std::shared_ptr<Connection> conn = connectionCreator_(true, connectionConfig_);
            if (conn)
            {
                conn->ownerPool_ = this;
                leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
                return conn;
            }
        }

        return nullptr;
    }

    /// @brief 移除弱引用已失效的借出记录（调用方必须持有 mutex_）
    void DbPool::PurgeExpiredConnectionsLocked()
    {
        for (auto it = leasedConnections_.begin(); it != leasedConnections_.end();)
        {
            if (it->second.expired())
            {
                it = leasedConnections_.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    /// @brief 收集待关闭连接并清空空闲、借出容器（调用方必须持有 mutex_）
    std::vector<std::shared_ptr<Connection>> DbPool::TakeConnectionsLocked(bool& hadBorrowed)
    {
        hadBorrowed = false;
        PurgeExpiredConnectionsLocked();

        std::vector<std::shared_ptr<Connection>> closing;
        closing.reserve(idleQueue_.size() + leasedConnections_.size());
        while (!idleQueue_.empty())
        {
            if (idleQueue_.front())
            {
                closing.push_back(std::move(idleQueue_.front()));
            }
            idleQueue_.pop();
        }

        for (auto& entry : leasedConnections_)
        {
            if (std::shared_ptr<Connection> conn = entry.second.lock())
            {
                closing.push_back(std::move(conn));
                hadBorrowed = true;
            }
        }
        leasedConnections_.clear();
        return closing;
    }

    /// @brief 校验借出记录、检查连接可用性，并归还到空闲队列或交给等待者
    DbPoolResult DbPool::ReConnection(std::shared_ptr<Connection> conn)
    {
        if (!conn)
        {
            Utils::Out::Release::outErr("归还了空连接");
            return DbPoolResult::InvalidParam;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!connectionCreator_)
            {
                Utils::Out::Release::outErr("连接池未初始化或已关闭，无法归还连接");
                return DbPoolResult::NotInitialized;
            }
            if (leasedConnections_.find(conn.get()) == leasedConnections_.end())
            {
                Utils::Out::Release::outErr("归还了不属于当前借出记录的连接");
                return DbPoolResult::NotLeased;
            }
        }

        DbPoolResult result = DbPoolResult::Success;
        // Ping 在锁外执行，避免网络/驱动检查阻塞连接池其他操作
        if (!conn->Ping())
        {
            Utils::Out::Release::outMsg("归还的连接不可用，准备销毁并重建");
            const bool tempConnect = conn->GetTempConnect();

            // 移除旧连接记录并用同一套类型和配置重建替代连接
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!connectionCreator_)
                {
                    Utils::Out::Release::outErr("连接池已关闭，无法重建借出连接");
                    return DbPoolResult::NotInitialized;
                }
                leasedConnections_.erase(conn.get());
                conn.reset();

                std::shared_ptr<Connection> replacement = connectionCreator_(tempConnect, connectionConfig_);
                if (!replacement)
                {
                    Utils::Out::Release::outErr("归还的连接重连失败");
                    return DbPoolResult::Failed;
                }
                replacement->ownerPool_ = this;
                leasedConnections_.insert_or_assign(replacement.get(), std::weak_ptr<Connection>(replacement));
                conn = std::move(replacement);
                result = DbPoolResult::Rebuilt;
            }
        }

        // 在锁内决定是交接给等待者还是放回空闲队列
        WaitCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!connectionCreator_)
            {
                Utils::Out::Release::outErr("连接池已关闭，无法完成连接归还");
                return DbPoolResult::NotInitialized;
            }
            const auto it = leasedConnections_.find(conn.get());
            if (it == leasedConnections_.end())
            {
                Utils::Out::Release::outErr("归还连接时借出记录已失效");
                return DbPoolResult::NotLeased;
            }
            if (!waitQueue_.empty())
            {
                cb = std::move(waitQueue_.front());
                waitQueue_.pop();
            }
            else
            {
                // 空闲计时从归还池的这一刻开始，监控线程据此计算空闲超时
                conn->SetUpdateLastTime();
                leasedConnections_.erase(it);
                idleQueue_.push(std::move(conn));
                return result;
            }
        }

        if (cb)
        {
            cb(std::move(conn)); // 借出记录转移给等待回调，回调返回后由回调负责归还
        }
        return result;
    }

    /// @brief 记录借出连接成功执行的查询：SELECT 写入统一缓存，其他语句清空缓存
    void DbPool::RecordConnectionQuery(const std::string& sql, const QueryResult& result)
    {
        if (!result.ok)
        {
            return;
        }
        if (IsSelectStatement(sql))
        {
            cacheState_->PutQuery(sql, result);
        }
        else
        {
            RecordConnectionWrite(sql);
        }
    }

    /// @brief 借出连接成功执行原始 SQL 后清空缓存，并在可识别目标表时计入修改频率
    void DbPool::RecordConnectionWrite(const std::string& sql)
    {
        std::string table;
        if (ExtractModifiedTable(sql, table))
        {
            cacheState_->OnTableModified(table);
        }
        else
        {
            cacheState_->InvalidateAllData();
        }
    }

    /// @brief 借出连接通过已知表名的 DML 接口成功写入后清空缓存并更新修改频率
    void DbPool::RecordConnectionTableWrite(const std::string& table)
    {
        cacheState_->OnTableModified(table);
    }

    /// @brief 先查统一缓存，未命中再自动借出连接执行查询
    QueryResult DbPool::Query(const std::string& sql, bool* cacheHit)
    {
        if (cacheHit != nullptr)
        {
            *cacheHit = false;
        }
        const bool cacheable = IsSelectStatement(sql);
        if (cacheable)
        {
            QueryResult cachedResult;
            if (cacheState_->GetQuery(sql, cachedResult))
            {
                if (cacheHit != nullptr)
                {
                    *cacheHit = true;
                }
                return cachedResult;
            }
        }

        std::shared_ptr<Connection> connection = GetConnection();
        if (!connection)
        {
            return MakeQueryError(QueryStatus::NotConnected, "无法获取连接：连接池未初始化、已关闭或没有空闲连接");
        }
        ConnectionLease lease(*this, std::move(connection));
        return lease->Query(sql);
    }

    /// @brief 自动借出连接并执行不返回结果集的 SQL；成功后清空已缓存的数据
    bool DbPool::QueryNoReturn(const std::string& sql)
    {
        std::shared_ptr<Connection> connection = GetConnection();
        if (!connection)
        {
            return false;
        }
        ConnectionLease lease(*this, std::move(connection));
        return lease->QueryNoReturn(sql);
    }

    /// @brief 有空闲连接时立即交付，否则将回调放入等待队列
    DbPoolResult DbPool::WaitForConnection(WaitCallback cb)
    {
        if (!cb)
        {
            return DbPoolResult::InvalidParam;
        }

        std::shared_ptr<Connection> conn;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!connectionCreator_)
            {
                return DbPoolResult::NotInitialized;
            }
            // 清理因调用方放弃借出连接而产生的失效记录
            PurgeExpiredConnectionsLocked();

            if (!idleQueue_.empty())
            {
                conn = std::move(idleQueue_.front());
                idleQueue_.pop();
                leasedConnections_.insert_or_assign(conn.get(), std::weak_ptr<Connection>(conn));
            }
            else
            {
                if (waitQueue_.size() >= poolConfig_.waitQueueMax)
                {
                    Utils::Out::Release::outMsg("等待队列已满，拒绝等待");
                    return DbPoolResult::WaitQueueFull;
                }

                // 当前无空闲连接，仅排队回调，等待后续 ReConnection 唤醒
                waitQueue_.push(std::move(cb));
                return DbPoolResult::Success;
            }
        }

        // 回调在锁外执行，由回调负责最终归还这个 shared_ptr
        cb(std::move(conn));
        return DbPoolResult::Success;
    }

    /// @brief 读取当前等待队列长度
    size_t DbPool::WaitQueueSize()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return waitQueue_.size();
    }

    /// @brief 设置停止标志并唤醒监控线程，不等待其退出
    void DbPool::StopMonitor()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_.store(true);
        }
        monitorCv_.notify_all();
    }

    /// @brief 停止监控并关闭全部连接；关闭时仍被借出的连接也会被强制关闭并失效
    DbPoolResult DbPool::shutdown()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            shuttingDown_ = true;
        }
        StopBackup();
        StopMonitor();
        if (monitorThread_.joinable())
        {
            monitorThread_.join();
        }

        std::vector<std::shared_ptr<Connection>> closing;
        bool hadBorrowed = false;
        {
            // 监控线程已退出；在锁内收集空闲与借出连接，清空容器并停止后续借出
            std::lock_guard<std::mutex> lock(mutex_);
            closing = TakeConnectionsLocked(hadBorrowed);
            while (!waitQueue_.empty())
            {
                waitQueue_.pop();
            }
            connectionCreator_ = nullptr;
            shuttingDown_ = false;
        }

        // 在锁外关闭底层数据库句柄；借出连接对象由调用方持有的 shared_ptr 维持生命周期
        for (const std::shared_ptr<Connection>& conn : closing)
        {
            if (conn)
            {
                conn->ownerPool_ = nullptr;
                conn->Close();
            }
        }
        cacheState_->Clear();

        if (hadBorrowed)
        {
            Utils::Out::Release::outErr("关闭连接池时仍有借出连接未归还，相关连接已强制关闭并失效");
            return DbPoolResult::ClosedWithBorrowed;
        }

        Utils::Out::Release::outMsg("连接池已关闭");
        return DbPoolResult::Success;
    }

    /// @brief 设置（替换）备份组件
    void DbPool::SetBackupComponent(std::shared_ptr<DbPoolBackupBase> component)
    {
        std::lock_guard<std::mutex> lock(backupMutex_);
        backupComponent_ = std::move(component);
    }

    /// @brief 设置自动数据库快照间隔，并唤醒运行中的备份任务重新调度
    void DbPool::SetSnapshotIntervalSeconds(unsigned int seconds)
    {
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            snapshotIntervalOverrideSeconds_ = seconds;
            ++snapshotIntervalRevision_;
        }
        backupCv_.notify_all();
    }

    /// @brief 启动备份任务；未注册备份组件时抛出异常
    DbPoolResult DbPool::StartBackup(const DbPoolBackupConfig& config)
    {
        std::shared_ptr<DbPoolBackupBase> component;
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            component = backupComponent_;
        }
        if (!component)
        {
            throw std::runtime_error("备份不可用：当前进程未加载或未注册备份组件");
        }
        if (config.intervalSeconds == 0)
        {
            Utils::Out::Release::outErr("备份配置非法：备份间隔必须大于 0");
            return DbPoolResult::InvalidParam;
        }
        const int modeValue = static_cast<int>(config.mode);
        if (modeValue < static_cast<int>(DbPoolBackupMode::FileOnly) ||
            modeValue > static_cast<int>(DbPoolBackupMode::Both))
        {
            Utils::Out::Release::outErr("备份配置非法：备份形式无效");
            return DbPoolResult::InvalidParam;
        }
        const bool databaseMode =
            config.mode == DbPoolBackupMode::DatabaseOnly || config.mode == DbPoolBackupMode::Both;
        if (databaseMode)
        {
            if (config.targetDatabaseType.empty())
            {
                Utils::Out::Release::outErr("备份配置非法：数据库快照必须指定目标数据库类型");
                return DbPoolResult::InvalidParam;
            }
            if (!config.targetConnectionConfig.has_value())
            {
                Utils::Out::Release::outErr("备份配置非法：数据库快照必须提供目标数据库连接配置");
                return DbPoolResult::InvalidParam;
            }
        }

        std::string componentName;
        try
        {
            componentName = component->Name();
        }
        catch (const std::exception& ex)
        {
            Utils::Out::Release::outErr(std::string("获取备份组件名称失败：") + ex.what());
            return DbPoolResult::Failed;
        }
        catch (...)
        {
            Utils::Out::Release::outErr("获取备份组件名称时发生未知异常");
            return DbPoolResult::Failed;
        }

        // 串行化启动/停止，保证备份线程和运行状态一致
        std::lock_guard<std::mutex> lifecycleLock(backupLifecycleMutex_);

        std::any connectionConfigSnapshot;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!connectionCreator_ || shuttingDown_)
            {
                return DbPoolResult::NotInitialized;
            }
            connectionConfigSnapshot = connectionConfig_;
        }

        // 由备份组件根据当前连接池配置解析备份源
        DbPoolBackupSource source;
        std::string error;
        bool resolved = false;
        try
        {
            resolved = component->ResolveSource(connectionConfigSnapshot, source, error);
        }
        catch (const std::exception& ex)
        {
            error = ex.what();
        }
        catch (...)
        {
            error = "解析备份源时发生未知异常";
        }
        if (!resolved)
        {
            Utils::Out::Release::outErr("无法启动备份：" +
                                        (error.empty() ? "当前连接池不受已注册备份组件支持" : error));
            return DbPoolResult::InvalidParam;
        }

        // 最终启动前重新确认连接池状态，避免与 shutdown 竞争
        {
            std::lock_guard<std::mutex> poolLock(mutex_);
            if (!connectionCreator_ || shuttingDown_)
            {
                return DbPoolResult::NotInitialized;
            }
            std::lock_guard<std::mutex> backupLock(backupMutex_);
            if (backupRunning_)
            {
                Utils::Out::Release::outErr("备份任务已经在运行，请先停止");
                return DbPoolResult::AlreadyInitialized;
            }
            if (backupThread_.joinable())
            {
                // 上一次备份线程已结束且不再使用任何锁，回收其线程资源
                backupThread_.join();
            }

            backupStatus_ = DbPoolBackupStatus{};
            backupStatus_.component = componentName;
            backupStop_ = false;
            backupRunning_ = true;
            try
            {
                backupThread_ = std::thread(&DbPool::BackupLoop, this, config, std::move(source),
                                            std::move(component), componentName);
            }
            catch (const std::exception& ex)
            {
                backupRunning_ = false;
                backupStatus_ = DbPoolBackupStatus{};
                Utils::Out::Release::outErr(std::string("启动备份线程失败：") + ex.what());
                return DbPoolResult::Failed;
            }
        }
        Utils::Out::Release::outMsg("备份任务已启动");
        return DbPoolResult::Success;
    }

    /// @brief 停止备份任务并等待当前备份完成
    DbPoolResult DbPool::StopBackup()
    {
        std::lock_guard<std::mutex> lifecycleLock(backupLifecycleMutex_);
        std::thread threadToJoin;
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            backupStop_ = true;
            backupCv_.notify_all();
            if (backupThread_.joinable())
            {
                threadToJoin = std::move(backupThread_);
            }
        }
        if (threadToJoin.joinable())
        {
            threadToJoin.join();
        }
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            backupRunning_ = false;
        }
        return DbPoolResult::Success;
    }

    /// @brief 读取备份任务是否正在运行
    bool DbPool::IsBackupRunning()
    {
        std::lock_guard<std::mutex> lock(backupMutex_);
        return backupRunning_;
    }

    /// @brief 获取备份状态快照
    DbPoolBackupStatus DbPool::GetBackupStatus()
    {
        std::lock_guard<std::mutex> lock(backupMutex_);
        DbPoolBackupStatus status = backupStatus_;
        status.running = backupRunning_;
        return status;
    }

    /// @brief 立即备份一次，之后按配置间隔周期备份，直到收到停止请求
    void DbPool::BackupLoop(DbPoolBackupConfig config, DbPoolBackupSource source,
                            std::shared_ptr<DbPoolBackupBase> component, std::string componentName)
    {
        const bool snapshotMode = config.mode == DbPoolBackupMode::DatabaseOnly ||
                                  config.mode == DbPoolBackupMode::Both;
        const auto effectiveIntervalSeconds = [this, &config, snapshotMode]() -> unsigned int
        {
            if (snapshotMode && snapshotIntervalOverrideSeconds_ > 0)
            {
                return snapshotIntervalOverrideSeconds_;
            }
            return config.intervalSeconds;
        };
        while (true)
        {
            {
                std::lock_guard<std::mutex> lock(backupMutex_);
                if (backupStop_)
                {
                    break;
                }
            }

            DbPoolBackupReport report;
            std::string error;
            bool succeeded = false;
            try
            {
                succeeded = component->Backup(source, config, report, error);
            }
            catch (const std::exception& ex)
            {
                error = ex.what();
            }
            catch (...)
            {
                error = "备份过程中发生未知异常";
            }

            const std::string failure = error.empty() ? std::string("未知错误") : error;
            {
                std::lock_guard<std::mutex> lock(backupMutex_);
                backupStatus_.lastSucceeded = succeeded;
                backupStatus_.lastError = succeeded ? std::string() : failure;
                backupStatus_.lastFileOutput = report.fileOutput;
                backupStatus_.lastDatabaseOutput = report.databaseOutput;
                backupStatus_.lastWarnings = report.warnings;
                if (!report.fileOutput.empty())
                {
                    backupStatus_.lastBackupOutput = report.fileOutput;
                }
                else if (!report.databaseOutput.empty())
                {
                    backupStatus_.lastBackupOutput = report.databaseOutput;
                }
                else
                {
                    backupStatus_.lastBackupOutput.clear();
                }
            }
            for (const std::string& warning : report.warnings)
            {
                Utils::Out::Release::outWarn(componentName + " 备份告警：" + warning);
            }
            if (succeeded)
            {
                std::string outputs;
                if (!report.fileOutput.empty())
                {
                    outputs = "文件=" + report.fileOutput;
                }
                if (!report.databaseOutput.empty())
                {
                    if (!outputs.empty())
                    {
                        outputs += "；";
                    }
                    outputs += "数据库=" + report.databaseOutput;
                }
                if (outputs.empty())
                {
                    outputs = "无输出";
                }
                Utils::Out::Release::outMsg(componentName + " 备份成功：" + outputs);
            }
            else
            {
                Utils::Out::Release::outErr(componentName + " 备份失败：" + failure);
            }

            std::unique_lock<std::mutex> lock(backupMutex_);
            bool stopped = false;
            while (!backupStop_)
            {
                const unsigned long long revision =
                    snapshotMode ? snapshotIntervalRevision_ : 0;
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::seconds(effectiveIntervalSeconds());
                bool intervalChanged = false;
                while (!backupStop_)
                {
                    const std::cv_status waitStatus = backupCv_.wait_until(lock, deadline);
                    if (backupStop_)
                    {
                        break;
                    }
                    if (snapshotMode && snapshotIntervalRevision_ != revision)
                    {
                        intervalChanged = true;
                        break;
                    }
                    if (waitStatus == std::cv_status::timeout)
                    {
                        break;
                    }
                }
                if (backupStop_)
                {
                    stopped = true;
                    break;
                }
                if (!intervalChanged)
                {
                    break;
                }
            }
            if (stopped)
            {
                break;
            }
        }

        std::lock_guard<std::mutex> lock(backupMutex_);
        backupRunning_ = false;
    }

    /// @brief 按主键读取一行；热点表命中统一缓存时直接返回
    QueryResult DbPool::SelectCachedRow(const std::string& table, const std::vector<DbFieldValue>& primaryKey,
                                        bool* cacheHit)
    {
        if (cacheHit != nullptr)
        {
            *cacheHit = false;
        }

        std::shared_ptr<Connection> connection = GetConnection();
        if (!connection)
        {
            return MakeQueryError(QueryStatus::NotConnected, "连接池未初始化或已关闭");
        }
        ConnectionLease lease(*this, std::move(connection));

        TableKeyInfo info;
        std::string error;
        if (!LoadTableKeyInfo(*lease, table, info, error))
        {
            Utils::Out::Release::outErr("SelectCachedRow 失败：" + error);
            return MakeQueryError(QueryStatus::InvalidParam, error);
        }
        std::vector<DbValue> keyValues;
        std::vector<DbCondition> conditions;
        if (!BuildPrimaryKeyInput(info, primaryKey, keyValues, conditions, error))
        {
            Utils::Out::Release::outErr("SelectCachedRow 失败：" + error);
            return MakeQueryError(QueryStatus::InvalidParam, error);
        }

        QueryResult result;
        const std::string sql = lease->BuildSelectWhereSql("*", table, conditions, QueryPage{}, result);
        if (sql.empty())
        {
            Utils::Out::Release::outErr("SelectCachedRow 失败：" + result.error);
            return result;
        }

        QueryResult cachedResult;
        if (cacheState_->GetHotTableQuery(table, sql, cachedResult))
        {
            if (cacheHit != nullptr)
            {
                *cacheHit = true;
            }
            return cachedResult;
        }

        result = lease->QueryImpl(sql);
        if (result.ok)
        {
            cacheState_->PutHotTableQuery(table, sql, result);
        }
        return result;
    }

    /// @brief 插入一行并写穿数据库；成功后清表缓存并记录一次修改
    DbResult DbPool::InsertCachedRow(const std::string& table, const std::vector<DbFieldValue>& fields)
    {
        std::shared_ptr<Connection> connection = GetConnection();
        if (!connection)
        {
            return DbResult::NotConnected;
        }
        ConnectionLease lease(*this, std::move(connection));

        TableKeyInfo info;
        std::string error;
        if (!LoadTableKeyInfo(*lease, table, info, error))
        {
            Utils::Out::Release::outErr("InsertCachedRow 失败：" + error);
            return DbResult::InvalidParam;
        }

        const DbResult result = lease->Insert(table, fields);
        return result;
    }

    /// @brief 按主键更新一行并写穿数据库；成功后清表缓存并记录一次修改
    DbResult DbPool::UpdateCachedRow(const std::string& table, const std::vector<DbFieldValue>& fields,
                                     const std::vector<DbFieldValue>& primaryKey)
    {
        std::shared_ptr<Connection> connection = GetConnection();
        if (!connection)
        {
            return DbResult::NotConnected;
        }
        ConnectionLease lease(*this, std::move(connection));

        TableKeyInfo info;
        std::string error;
        if (!LoadTableKeyInfo(*lease, table, info, error))
        {
            Utils::Out::Release::outErr("UpdateCachedRow 失败：" + error);
            return DbResult::InvalidParam;
        }
        std::vector<DbValue> keyValues;
        std::vector<DbCondition> conditions;
        if (!BuildPrimaryKeyInput(info, primaryKey, keyValues, conditions, error))
        {
            Utils::Out::Release::outErr("UpdateCachedRow 失败：" + error);
            return DbResult::InvalidParam;
        }

        const DbResult result = lease->Update(table, fields, conditions);
        return result;
    }

    /// @brief 按主键删除一行并写穿数据库；成功后清表缓存并记录一次修改
    DbResult DbPool::DeleteCachedRow(const std::string& table, const std::vector<DbFieldValue>& primaryKey)
    {
        std::shared_ptr<Connection> connection = GetConnection();
        if (!connection)
        {
            return DbResult::NotConnected;
        }
        ConnectionLease lease(*this, std::move(connection));

        TableKeyInfo info;
        std::string error;
        if (!LoadTableKeyInfo(*lease, table, info, error))
        {
            Utils::Out::Release::outErr("DeleteCachedRow 失败：" + error);
            return DbResult::InvalidParam;
        }
        std::vector<DbValue> keyValues;
        std::vector<DbCondition> conditions;
        if (!BuildPrimaryKeyInput(info, primaryKey, keyValues, conditions, error))
        {
            Utils::Out::Release::outErr("DeleteCachedRow 失败：" + error);
            return DbResult::InvalidParam;
        }

        const DbResult result = lease->DeleteWhere(table, conditions);
        return result;
    }

    /// @brief 清除指定表的行缓存
    void DbPool::InvalidateCachedTable(const std::string& table)
    {
        cacheState_->InvalidateTable(table);
    }

    /// @brief 清空全部缓存行与修改频率统计
    void DbPool::ClearCache()
    {
        cacheState_->Clear();
    }

    /// @brief 周期巡检空闲队列并回收超时临时连接，同时清理失效借出记录
    void DbPool::MonitorLoop()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stop_.load())
        {
            // 巡检间隔为超时时间的 1/3，并限制在 5~60 秒之间
            const int interval = std::max(5, std::min(60, poolConfig_.idleTimeoutSeconds / 3));
            monitorCv_.wait_for(lock, std::chrono::seconds(interval), [this]() { return stop_.load(); });

            if (stop_.load())
            {
                break;
            }

            // 本轮只检查进入循环时已有的空闲连接，避免持续有连接归还导致循环不结束
            const size_t count = idleQueue_.size();
            for (size_t i = 0; i < count; ++i)
            {
                std::shared_ptr<Connection> conn = std::move(idleQueue_.front());
                idleQueue_.pop();

                // 临时连接空闲超时：离开作用域时释放 shared_ptr，由连接析构函数关闭底层句柄
                if (conn->GetTempConnect() && poolConfig_.idleTimeoutSeconds < conn->GetIdleSeconds())
                {
                    continue;
                }

                idleQueue_.push(std::move(conn));
            }
            PurgeExpiredConnectionsLocked();
        }
    }
} // namespace Sql
