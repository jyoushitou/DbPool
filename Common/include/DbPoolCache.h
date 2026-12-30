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
    /// @details 包含两部分缓存：
    ///          1) 热点表主键行缓存：由 SelectCachedRow/InsertCachedRow/UpdateCachedRow/DeleteCachedRow 使用；
    ///             按 hotWindowSeconds 的滑动时间窗统计修改频率，只缓存最近修改最频繁的前 hotTableCount 张表；
    ///             主键行按 LRU 保留，合计最多 maxCachedRows 行；每个行项在最后一次命中后 cacheTtlSeconds 秒过期。
    ///             直接通过 Connection 执行的操作不参与该缓存。
    ///          2) 查询结果缓存：DbPool::Query(sql) 先按 SQL 文本查缓存，未命中再获取连接执行；只缓存成功的
    ///             SELECT 结果，结果集按行保存，每行独立记录最近使用时间；同一 SQL 仅在整组行均未过期时命中，
    ///             命中会刷新整组行的时间。行项在最后一次使用后 cacheTtlSeconds 秒过期，查询条目按 maxCachedQueries
    ///             做 LRU；缓存 DML、QueryNoReturn、InvalidateCachedTable、ClearCache 会清空查询结果缓存。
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
