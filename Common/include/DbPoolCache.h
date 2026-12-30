/// @file        Common/include/DbPoolCache.h
/// @brief       连接池热点表主键行缓存配置
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>

namespace Sql
{
    /// @brief 连接池主键行缓存配置
    /// @details 缓存只作用于 DbPool 的缓存读写接口（SelectCachedRow/InsertCachedRow/UpdateCachedRow/
    ///          DeleteCachedRow）；直接通过 Connection 执行的操作不参与修改频率统计，也不读写本缓存。
    ///          修改频率按 hotWindowSeconds 的滑动时间窗统计，只缓存最近修改最频繁的前 hotTableCount 张表；
    ///          这些表的主键行按 LRU 保留，所有热点表合计最多缓存 maxCachedRows 行。
    struct DbPoolCacheConfig
    {
        bool enabled = true;                ///< 是否启用主键行缓存与修改频率统计
        unsigned int hotWindowSeconds = 60; ///< 热点表统计时间窗（秒），启用时必须大于 0
        std::size_t hotTableCount = 1;      ///< 缓存最近修改最频繁的表数量，启用时必须大于 0
        std::size_t maxCachedRows = 1024;   ///< 所有热点表合计最多缓存的主键行数，启用时必须大于 0
    };
} // namespace Sql
