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
    /// @details 连接池只维护一份缓存，以 SQL 文本为键保存成功的 SELECT 结果，结果集按行缓存：
    ///          DbPool::Query(sql) 和由 DbPool 借出的 Connection 读写同一份缓存；SelectCachedRow 根据主键条件生成
    ///          SELECT SQL，并只在表属于当前热点表时使用这份缓存。所有条目共享同一 LRU 和容量 maxCachedRows
    ///          （按缓存行数计，空结果条目按 1 行计）；每个行项在最后一次使用后 cacheTtlSeconds 秒过期，同一 SQL
    ///          仅在整组行都未过期时命中，命中会刷新整组行的时间。
    ///          修改频率统计覆盖所有由本池管理的连接成功执行且能确定目标表的数据写入：DML 辅助接口使用已知表名，
    ///          原始 SQL 使用解析出的单表目标表；按 hotWindowSeconds 滑动时间窗选择前 hotTableCount 张热点表。
    ///          成功的非 SELECT 查询、缓存 DML、QueryNoReturn、InvalidateCachedTable、ClearCache 会清空缓存数据；
    ///          成功的 DML 写入还会更新修改频率（ClearCache 会清空统计）。无法确定目标表的原始 SQL 或 DDL 仍会
    ///          清空缓存，但不计入表修改频率。独立创建的 Connection 不读写连接池缓存，也不计入统计。
    struct DbPoolCacheConfig
    {
        bool enabled = true;                ///< 是否启用主键行缓存、查询结果缓存与修改频率统计
        unsigned int hotWindowSeconds = 60; ///< 热点表统计时间窗（秒），启用时必须大于 0
        std::size_t hotTableCount = 1;      ///< 缓存最近修改最频繁的表数量，启用时必须大于 0
        std::size_t maxCachedRows = 1024;   ///< 统一缓存最多保存的行数（空结果条目按 1 行计），启用时必须大于 0
        unsigned int cacheTtlSeconds = 24U * 60U * 60U; ///< 缓存行/查询结果行最后一次使用后的过期时间（秒），默认 24 小时
    };
} // namespace Sql
