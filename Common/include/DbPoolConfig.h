/// @file        Common/include/DbPoolConfig.h
/// @brief       通用数据库连接池配置
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>

namespace Sql
{
    

    /// @brief 通用连接池配置
    struct DbPoolConfig
    {
        int initSize = 1;                    ///< 初始化时预创建的连接数
        int maxSize = 8;                     ///< 最大连接数（含借出的连接）
        int idleTimeoutSeconds = 60;         ///< 临时连接最大空闲秒数
        std::size_t waitQueueMax = 1000;     ///< 等待队列上限；0 表示不允许排队
    };
} // namespace Sql
