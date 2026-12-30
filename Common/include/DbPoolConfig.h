/// @file        Common/include/DbPoolConfig.h
/// @brief       数据库连接配置与连接池配置
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>
#include <string>

#include "DbPoolBackup.h"
#include "DbPoolCache.h"

namespace Sql
{
    /// @brief 连接池操作返回结果
    enum class DbPoolResult : int
    {
        Success = 0,            ///< 操作成功
        Failed = 1,             ///< 连接创建、初始化或重建失败
        InvalidParam = 2,       ///< 参数非法
        AlreadyInitialized = 3, ///< 连接池已经初始化
        NotInitialized = 4,     ///< 连接池未初始化或已经关闭
        WaitQueueFull = 5,      ///< 等待队列已满
        ClosedWithBorrowed = 6, ///< shutdown 已完成，但关闭时仍有调用方持有借出连接
        NotLeased = 7,          ///< 归还的连接不在当前借出记录中
        Rebuilt = 8             ///< 归还时 Ping 失败，已重建并归还替代连接
    };

    /// @brief 数据库连接公共配置（地址、端口、账号、密码、数据库名和建连超时），各数据库 Config 可继承
    struct ConnectionConfig
    {
        std::string host = "127.0.0.1";   ///< 服务器地址（主机名、IP 或数据库实例地址）
        unsigned short port = 0;          ///< 服务器端口；0 表示未指定，由适配组件决定
        std::string user;                 ///< 账号
        std::string password;             ///< 密码
        std::string database;             ///< 数据库名
        unsigned int connectTimeoutSeconds = 5; ///< 建连超时（秒）
    };

    /// @brief 通用连接池配置
    struct DbPoolConfig
    {
        int initSize = 1;                    ///< 初始化时预创建的连接数
        int maxSize = 8;                     ///< 最大连接数（含借出的连接）
        int idleTimeoutSeconds = 60;         ///< 临时连接最大空闲秒数
        std::size_t waitQueueMax = 1000;     ///< 等待队列上限；0 表示不允许排队
        DbPoolBackupConfig backup;           ///< 通用备份配置（默认关闭）
        DbPoolCacheConfig cache;             ///< 统一缓存与热点表统计配置（默认启用）
    };
} // namespace Sql
