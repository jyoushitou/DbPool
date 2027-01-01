/// @file        source/source/DbPoolCache.cpp
/// @brief       通用数据库连接池的缓存状态与查询缓存接口实现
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

#include "DbPoolQuerySupport.h"
#include "Utils.h"

namespace Sql
{
    using Detail::BuildPrimaryKeyInput;
    using Detail::ConnectionLease;
    using Detail::ExtractModifiedTable;
    using Detail::IsSelectStatement;
    using Detail::LoadTableKeyInfo;
    using Detail::MakeQueryError;
    using Detail::TableKeyInfo;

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

    DbPool::DbPool() : cacheState_(std::make_unique<CacheState>())
    {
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

    /// @brief 应用连接池的缓存配置（由 initImpl 调用）
    void DbPool::ConfigureCacheState(const DbPoolCacheConfig& config)
    {
        cacheState_->Configure(config);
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

} // namespace Sql
