/// @file        Common/include/DbPoolConfig.h
/// @brief       数据库连接配置、连接池配置与操作结果
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>
#include <string>

namespace Sql
{
    /// @brief 数据库操作的返回结果
    enum class DbResult : int
    {
        Success = 0,      ///< 操作成功
        Failed = 1,       ///< 数据库执行失败
        Disabled = 2,     ///< 接口被开关禁用（例如 DDL）
        NotConnected = 3, ///< 连接尚未建立或已断开
        InvalidParam = 4  ///< 参数校验失败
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
    };
} // namespace Sql
