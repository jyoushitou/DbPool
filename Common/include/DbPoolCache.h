/// @file        Common/include/DbPoolCache.h
/// @brief       连接池主键行缓存与查询结果缓存配置
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>

namespace Sql
{
    /// @brief 连接池缓存配置
    /// @details 包含两部分缓存，仅当前 DbPool 及其借出的 Connection 参与：
    ///          1) 热点表主键行缓存：只有 SelectCachedRow/InsertCachedRow/UpdateCachedRow/DeleteCachedRow 会写入该缓存；
    ///             按 hotWindowSeconds 的滑动时间窗统计修改频率，只缓存最近修改最频繁的前 hotTableCount 张表；
    ///             主键行按 LRU 保留，合计最多 maxCachedRows 行；每个行项在最后一次命中后 cacheTtlSeconds 秒过期。
    ///             借出连接和独立 Connection 执行的操作不会写入行缓存，也不计入修改频率。
    ///          2) 查询结果缓存：DbPool::Query(sql) 先按 SQL 文本查缓存，未命中再获取连接执行；由 DbPool 借出的
    ///             Connection 执行成功的 SELECT 也会写入该缓存。只缓存成功的 SELECT 结果，结果集按行保存，每行独立
    ///             记录最近使用时间；同一 SQL 仅在整组行均未过期时命中，命中会刷新整组行的时间。行项在最后一次使用后
    ///             cacheTtlSeconds 秒过期，查询条目按 maxCachedQueries 做 LRU。
    ///          成功的非 SELECT 查询、缓存 DML、QueryNoReturn、InvalidateCachedTable、ClearCache 会清空缓存数据；
    ///          其中借出连接和 QueryNoReturn 触发的清空保留修改频率统计。独立创建的 Connection 不读写连接池缓存。
    struct DbPoolCacheConfig
    {
        bool enabled = true;                ///< 是否启用主键行缓存、查询结果缓存与修改频率统计
        unsigned int hotWindowSeconds = 60; ///< 热点表统计时间窗（秒），启用时必须大于 0
        std::size_t hotTableCount = 1;      ///< 缓存最近修改最频繁的表数量，启用时必须大于 0
        std::size_t maxCachedRows = 1024;   ///< 热点表主键行缓存合计最多缓存的行数，启用时必须大于 0
        std::size_t maxCachedQueries = 256; ///< 查询结果缓存最多保留的 SQL 条目数，启用时必须大于 0
        unsigned int cacheTtlSeconds = 24U * 60U * 60U; ///< 缓存行/查询结果行最后一次使用后的过期时间（秒），默认 24 小时
    };
} // namespace Sql
