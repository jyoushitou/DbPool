/// @file        source/include/DbPool.h
/// @brief       通用数据库连接池：基于 IConnection 与连接工厂完成连接复用、等待队列和空闲回收
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>

#include "IConnection.h"

namespace Sql
{
    /// @class       DbPool
    /// @brief       通用数据库连接池
    /// @details     连接池只依赖 IConnection 和 Factory，不关心具体数据库。
    ///              调用方通过 Factory 创建 MySQL / SQLite / PostgreSQL / SQL Server 的 Connection 或自己的连接实现。
    /// @warning     驱动对象（Factory 捕获的资源）的生命周期必须覆盖连接池的使用期
    class DbPool
    {
    public:
        /// @brief 连接池配置
        struct Config
        {
            int initSize = 1;              ///< 初始化时预创建的连接数
            int maxSize = 8;               ///< 最大连接数（含借出的连接）
            int idleTimeoutSeconds = 60;   ///< 临时连接最大空闲秒数
            size_t waitQueueMax = 1000;    ///< 等待队列上限；0 表示不允许排队
        };

        /// @brief 连接工厂：true 表示创建临时连接，返回 nullptr 表示创建/连接失败
        using Factory = std::function<IConnection*(bool tempConnect)>;

        /// @brief 等待连接的回调类型：回调拿到连接后自行负责归还（ReConnection）
        using WaitCallback = std::function<void(IConnection*)>;

        DbPool() = default;
        ~DbPool();

        DbPool(const DbPool&) = delete;
        DbPool& operator=(const DbPool&) = delete;

        /// @brief      初始化连接池
        /// @param[in]  config  连接池配置
        /// @param[in]  factory 连接工厂（不能为空）
        /// @return     true 初始化成功；false 配置/工厂非法或预创建连接失败
        bool init(const Config& config, Factory factory);

        /// @brief      获取一条连接
        /// @return     连接对象；没有空闲连接且已达上限或创建失败时返回 nullptr
        IConnection* GetConnection();

        /// @brief      归还连接
        /// @details    Ping 失败会销毁并用 Factory 重建；有等待者时直接交给队首回调
        void ReConnection(IConnection* conn);

        /// @brief      排队等待连接；若当前已有空闲连接会立即把连接交给回调
        /// @return     true 已入队或已立即交付；false 等待队列已满
        bool WaitForConnection(WaitCallback cb);

        /// @brief      当前等待队列长度
        size_t WaitQueueSize();

        /// @brief      请求停止监控线程（不等待退出）
        void StopMonitor();

        /// @brief      关闭连接池：停止监控、删除空闲连接并清空等待队列
        /// @return     true 所有连接已归还并关闭；false 仍有借出的连接未归还
        bool shutdown();

    private:
        void MonitorLoop();

        Config config_;                                 ///< 连接池配置
        Factory factory_;                               ///< 连接工厂
        std::queue<IConnection*> idleQueue_;            ///< 空闲连接队列
        int connectionCount_ = 0;                       ///< 当前连接总数（含借出的）
        std::mutex mutex_;                              ///< 保护队列、计数和等待队列
        std::thread monitorThread_;                     ///< 监控线程
        std::atomic<bool> stop_{false};                 ///< 停止标志
        std::condition_variable monitorCv_;             ///< 监控线程等待/唤醒
        std::queue<WaitCallback> waitQueue_;            ///< 等待连接的回调队列
    };
} // namespace Sql
