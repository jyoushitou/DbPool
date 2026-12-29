/// @file        source/include/DbPool.h
/// @brief       通用数据库连接池：基于 Connection 与连接工厂完成连接复用、等待队列和空闲回收
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>

#include "Connection.h"
#include "DbPoolConfig.h"

namespace Sql
{
    /// @class       DbPool
    /// @brief       通用数据库连接池
    /// @details     连接池只依赖 Connection、DbPoolConfig 和 Factory，不关心具体数据库。
    ///              调用方通过 Factory 创建 MySQL / SQLite / PostgreSQL / SQL Server 的 Connection 或自己的连接实现。
    ///              采用懒汉单例；空闲连接由池强持有，借出期间池只保存 weak_ptr，连接由调用方通过 shared_ptr 持有。
    ///              可通过 Connection::AsShared<T>() 取得指定子类的共享指针。
    /// @warning     驱动对象（Factory 捕获的资源）的生命周期必须覆盖连接池的使用期
    /// @warning     连接池析构时会主动调用 Connection::Close() 关闭仍被借出的连接；析构期间不得并发使用这些连接
    class DbPool
    {
    public:
        /// @brief 连接工厂：true 表示创建临时连接，返回 nullptr 表示创建/连接失败
        /// @warning 工厂返回的指针所有权会移交给连接池；连接池会立即用 shared_ptr 接管，请勿自行用 shared_ptr 管理
        using Factory = std::function<Connection*(bool tempConnect)>;

        /// @brief 等待连接的回调类型：回调拿到 shared_ptr 后自行负责归还（ReConnection）
        using WaitCallback = std::function<void(std::shared_ptr<Connection>)>;

        /// @brief      获取连接池单例（首次调用时创建，线程安全）
        static DbPool& Instance();

        DbPool(const DbPool&) = delete;
        DbPool& operator=(const DbPool&) = delete;

        /// @brief      初始化连接池
        /// @param[in]  config  连接池配置
        /// @param[in]  factory 连接工厂（不能为空）
        /// @return     true 初始化成功；false 配置/工厂非法或预创建连接失败
        bool init(const DbPoolConfig& config, Factory factory);

        /// @brief      获取一条连接
        /// @return     连接对象；没有空闲连接且已达上限或创建失败时返回空指针
        /// @note       借出期间连接由调用方通过 shared_ptr 持有，连接池只保留 weak_ptr；归还为空闲后由连接池强持有
        std::shared_ptr<Connection> GetConnection();

        /// @brief      归还连接
        /// @details    Ping 失败会移除旧连接并用 Factory 重建；有等待者时直接交给队首回调
        /// @param[in]  conn 当前借出的连接；归还后不得继续通过该指针访问连接
        void ReConnection(std::shared_ptr<Connection> conn);

        /// @brief      排队等待连接；若当前已有空闲连接会立即把连接交给回调
        /// @return     true 已入队或已立即交付；false 等待队列已满
        bool WaitForConnection(WaitCallback cb);

        /// @brief      当前等待队列长度
        size_t WaitQueueSize();

        /// @brief      请求停止监控线程（不等待退出）
        void StopMonitor();

        /// @brief      关闭连接池：停止监控、释放空闲连接并清空等待队列
        /// @return     true 所有连接已归还并关闭；false 仍有借出的连接未归还
        bool shutdown();

    private:
        DbPool() = default;
        ~DbPool();

        void MonitorLoop();

        /// @brief 清理已失效的借出连接记录（调用方须持有 mutex_）
        void PurgeExpiredConnectionsLocked();

        DbPoolConfig config_;                           ///< 连接池配置
        Factory factory_;                               ///< 连接工厂
        std::queue<std::shared_ptr<Connection>> idleQueue_; ///< 空闲连接队列，由连接池强持有
        std::unordered_map<Connection*, std::weak_ptr<Connection>> leasedConnections_; ///< 借出连接，仅弱引用跟踪
        std::mutex mutex_;                              ///< 保护连接队列与等待队列
        std::thread monitorThread_;                     ///< 监控线程
        std::atomic<bool> stop_{false};                 ///< 停止标志
        std::condition_variable monitorCv_;             ///< 监控线程等待/唤醒
        std::queue<WaitCallback> waitQueue_;            ///< 等待连接的回调队列
    };
} // namespace Sql
