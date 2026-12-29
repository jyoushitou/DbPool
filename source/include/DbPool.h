/// @file        source/include/DbPool.h
/// @brief       通用数据库连接池：懒汉单例、连接复用、等待队列与空闲回收
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <any>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Connection.h"
#include "DbPoolConfig.h"

namespace Sql
{
    /// @class       DbPool
    /// @brief       通用数据库连接池（懒汉单例）
    /// @details     连接池只依赖 Connection、DbPoolConfig 与后端连接配置类型，不关心具体数据库实现。
    ///              通过 Instance() 在首次调用时创建进程内唯一实例；通过
    ///              init<TConnection>(poolConfig, connectionConfig) 指定连接类型和连接配置。
    ///              池内直接保存 DbPoolConfig，并以类型擦除方式保存完整的后端连接配置副本。
    ///              空闲连接由池以 shared_ptr 强持有；借出期间池只保存 weak_ptr，连接由调用方通过 shared_ptr 持有。
    ///              后台监控线程按 idleTimeoutSeconds 回收临时空闲连接，并清理已失效的借出记录。
    ///              池内队列与借出记录由 mutex_ 保护；可通过 Connection::AsShared<T>() 获取子类共享指针。
    /// @warning     连接对象本身非线程安全，同一条连接同一时刻只能由一个线程使用
    /// @warning     数据库客户端驱动/运行库的生命周期必须覆盖连接池的使用期；
    ///              shutdown() 或析构关闭借出连接期间不得并发使用这些连接
    class DbPool
    {
    public:
        /// @brief 等待连接的回调类型：回调拿到 shared_ptr 后自行负责归还（ReConnection）
        using WaitCallback = std::function<void(std::shared_ptr<Connection>)>;

        /// @brief      获取连接池单例
        /// @return     进程内唯一的 DbPool 实例
        /// @note       首次调用 Instance() 时在函数局部静态区创建，C++11 起初始化过程线程安全；
        ///             实例直到进程结束时才析构
        static DbPool& Instance();

        /// @brief 禁止拷贝构造
        DbPool(const DbPool&) = delete;

        /// @brief 禁止拷贝赋值
        DbPool& operator=(const DbPool&) = delete;

        /// @brief      使用指定连接类型初始化连接池
        /// @tparam     TConnection 连接后端类型，须继承 Connection、支持 Connection(bool) 构造，
        ///                         并提供 bool Connect(const TConfig&)
        /// @tparam     TConfig     后端连接配置类型，由 connectionConfig 自动推导
        /// @param[in]  poolConfig       连接池配置
        /// @param[in]  connectionConfig 后端连接配置
        /// @return     Success 初始化成功；InvalidParam 配置非法；AlreadyInitialized 连接池已经初始化；
        ///             Failed 预创建连接失败
        /// @warning    TConnection 必须是完整类型，调用方需要包含对应适配组件的头文件；
        ///             TConfig 必须可拷贝构造，connectionConfig 会被复制并用 std::any 保存在连接池中
        /// @note       初始化时使用 std::make_shared<TConnection>(false) 创建 initSize 条常驻连接并调用
        ///             Connect(connectionConfig)；临时连接和 Ping 失败后的重建也使用同一份配置副本
        template <typename TConnection, typename TConfig>
        DbPoolResult init(const DbPoolConfig& poolConfig, const TConfig& connectionConfig)
        {
            static_assert(std::is_base_of<Connection, TConnection>::value,
                          "TConnection must derive from Sql::Connection");
            static_assert(std::is_constructible<TConnection, bool>::value,
                          "TConnection must be constructible from bool");

            std::any storedConfig = connectionConfig;
            ConnectionCreator creator = [](bool tempConnect, const std::any& config) -> std::shared_ptr<Connection>
            {
                const TConfig& backendConfig = std::any_cast<const TConfig&>(config);
                std::shared_ptr<TConnection> conn = std::make_shared<TConnection>(tempConnect);
                if (!conn->Connect(backendConfig))
                {
                    return nullptr;
                }
                return conn;
            };
            return initImpl(poolConfig, std::move(storedConfig), std::move(creator));
        }

        /// @brief      获取一条连接
        /// @return     连接对象；没有空闲连接且已达上限或创建失败时返回空指针
        /// @note       优先复用空闲连接；借出期间连接由调用方通过 shared_ptr 持有，连接池只保留 weak_ptr；
        ///             归还为空闲后由连接池重新强持有。没有空闲连接且未达 maxSize 时会创建临时连接；
        ///             未初始化或已 shutdown 时返回空指针
        std::shared_ptr<Connection> GetConnection();

        /// @brief      归还一条借出的连接
        /// @param[in]  conn 当前借出的连接；归还后不得继续通过该指针访问连接
        /// @return     Success 正常归还；Rebuilt Ping 失败后已重建替代连接；InvalidParam 连接为空；
        ///             NotInitialized 连接池未运行或已关闭；NotLeased 不在当前借出记录；Failed 重建失败
        /// @note       连接必须来自本连接池且处于借出状态。Ping 失败时会移除旧连接并创建替代连接；
        ///             有其他等待者时直接把 shared_ptr 交给队首回调，否则放回空闲队列并刷新空闲计时
        DbPoolResult ReConnection(std::shared_ptr<Connection> conn);

        /// @brief      等待获取连接
        /// @param[in]  cb 等待回调；有空闲连接时立即在当前线程调用，否则排队等待后续归还
        /// @return     Success 已入队或已立即交付；InvalidParam 回调无效；NotInitialized 连接池未运行或已关闭；
        ///             WaitQueueFull 等待队列已满
        /// @note       回调参数是连接池借出的 shared_ptr，回调取得后负责在不再使用时调用 ReConnection() 归还；
        ///             可在回调内把连接转交给其他线程或任务，但必须保证归还在对象生命周期内完成
        DbPoolResult WaitForConnection(WaitCallback cb);

        /// @brief      获取当前等待队列长度
        /// @return     正在等待连接的请求数
        size_t WaitQueueSize();

        /// @brief      请求停止监控线程
        /// @note       只设置停止标志并唤醒监控线程，不等待线程退出，也不释放任何连接；
        ///             需要完整关闭连接池请调用 shutdown()
        void StopMonitor();

        /// @brief      关闭连接池
        /// @return     Success 没有未归还的借出连接；ClosedWithBorrowed 关闭时仍有调用方持有借出连接
        /// @note       停止并等待监控线程退出，释放空闲连接，清空等待队列，并调用 Connection::Close() 关闭
        ///             仍存活的借出连接。关闭后这些连接立即失效，即使返回 false 也不能继续使用；对象内存在调用方
        ///             释放最后一个 shared_ptr 后回收。关闭后必须重新 init 才能再次借出连接
        DbPoolResult shutdown();

    private:
        /// @brief 禁止外部构造单例
        DbPool() = default;

        /// @brief 禁止外部析构单例；析构时关闭仍存活的空闲与借出连接
        ~DbPool();

        /// @brief 内部连接创建函数类型：参数为是否临时连接和已保存的后端配置
        using ConnectionCreator =
            std::function<std::shared_ptr<Connection>(bool tempConnect, const std::any& connectionConfig)>;

        /// @brief      执行连接池初始化
        /// @param[in]  poolConfig       连接池配置
        /// @param[in]  connectionConfig 完整后端连接配置副本
        /// @param[in]  creator          按连接类型创建连接的内部函数
        /// @return     Success 初始化成功；InvalidParam 参数非法；AlreadyInitialized 已经初始化；
        ///             Failed 预创建连接失败
        DbPoolResult initImpl(const DbPoolConfig& poolConfig, std::any connectionConfig, ConnectionCreator creator);

        /// @brief 监控线程主循环：定时回收空闲超时的临时连接并清理失效借出记录
        void MonitorLoop();

        /// @brief 清理已失效的借出连接记录（调用方须持有 mutex_）
        void PurgeExpiredConnectionsLocked();

        /// @brief 收集空闲连接和仍存活的借出连接，并清空对应容器（调用方须持有 mutex_）
        /// @param[out] hadBorrowed 是否存在仍被调用方持有的借出连接
        /// @return     等待在锁外关闭的连接列表
        std::vector<std::shared_ptr<Connection>> TakeConnectionsLocked(bool& hadBorrowed);

        DbPoolConfig poolConfig_;                                                      ///< 连接池配置
        std::any connectionConfig_;                                                    ///< 完整后端连接配置副本
        ConnectionCreator connectionCreator_;                                          ///< 模板 init 绑定的连接创建函数
        std::queue<std::shared_ptr<Connection>> idleQueue_;                            ///< 空闲连接队列，由连接池强持有
        std::unordered_map<Connection*, std::weak_ptr<Connection>> leasedConnections_; ///< 借出连接，仅弱引用跟踪
        std::mutex mutex_;                   ///< 保护连接队列、借出记录、等待队列和监控线程唤醒
        std::thread monitorThread_;          ///< 后台监控线程
        std::atomic<bool> stop_{false};      ///< 监控线程停止标志
        std::condition_variable monitorCv_;  ///< 唤醒监控线程退出等待
        std::queue<WaitCallback> waitQueue_; ///< 等待连接的回调队列
    };
} // namespace Sql
