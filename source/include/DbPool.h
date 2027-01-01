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
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Connection.h"
#include "DbPoolConfig.h"
#include "DbPoolSnapshot.h"

namespace Sql
{
    namespace Detail
    {
        /// @brief 判断连接类型是否提供备份组件注册函数
        template <typename T, typename = void>
        struct HasBackupComponentRegistration : std::false_type
        {
        };

        template <typename T>
        struct HasBackupComponentRegistration<T, std::void_t<decltype(T::RegisterBackupComponent())>>
            : std::true_type
        {
        };

        /// @brief 适配组件提供注册函数时，在初始化连接池前注册备份组件
        template <typename TConnection>
        void RegisterBackupComponentIfAvailable()
        {
            if constexpr (HasBackupComponentRegistration<TConnection>::value)
            {
                TConnection::RegisterBackupComponent();
            }
        }
    } // namespace Detail

    /// @class       DbPool
    /// @brief       通用数据库连接池（懒汉单例）
    /// @details     连接池只依赖 Connection、DbPoolConfig 与后端连接配置类型，不关心具体数据库实现。
    ///              通过 Instance() 在首次调用时创建进程内唯一实例；通过
    ///              init<TConnection>(poolConfig, connectionConfig) 指定连接类型和连接配置。
    ///              池内直接保存 DbPoolConfig，并以类型擦除方式保存完整的后端连接配置副本。
    ///              空闲连接由池以 shared_ptr 强持有；借出期间池只保存 weak_ptr，连接由调用方通过 shared_ptr 持有。
    ///              后台监控线程按 idleTimeoutSeconds 回收临时空闲连接，并清理已失效的借出记录。
    ///              通用备份默认关闭；备份组件由适配组件注册（SQLite 使用在线备份 API，MySQL 使用 mysqldump，
    ///              PostgreSQL 使用 pg_dump，SQL Server 生成 T-SQL 脚本），支持文件备份、独立数据库快照或两者同时；
    ///              也可通过 SetBackupComponent() 替换，核心库不依赖具体备份实现。
    ///              统一缓存默认启用：以 SQL 文本为键保存成功的 SELECT 结果，结果集按行保存并共享容量、LRU 与 TTL；
    ///              SelectCachedRow 会生成主键条件 SELECT，仅在表为当前热点表时使用该缓存；DbPool::Query 和
    ///              由本池借出的 Connection 也读写同一份缓存。修改频率统计覆盖所有由本池管理的连接成功执行且能
    ///              确定目标表的写入（含缓存写接口、借出连接的 DML 辅助接口和可识别目标表的原始 SQL），按滑动时间窗
    ///              选出热点表；独立创建的 Connection 不参与连接池缓存和统计。写入采用写穿并清空统一缓存。
    ///              池内队列与借出记录由 mutex_ 保护；可通过 Connection::AsShared<T>() 获取子类共享指针。
    /// @warning     连接对象本身非线程安全，同一条连接同一时刻只能由一个线程使用
    /// @warning     数据库客户端驱动/运行库的生命周期必须覆盖连接池的使用期；
    ///              shutdown() 或析构关闭借出连接期间不得并发使用这些连接
    class DbPool
    {
        friend class Connection;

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
        ///             Failed 预创建连接失败；启用备份后，也会返回备份启动失败的结果
        /// @throw      std::runtime_error 启用备份但未加载或未注册备份组件；
       /// @warning    TConnection 必须是完整类型，调用方需要包含对应适配组件的头文件；
        ///             TConfig 必须可拷贝构造，connectionConfig 会被复制并用 std::any 保存在连接池中
        /// @note       初始化时使用 std::make_shared<TConnection>(false) 创建 initSize 条常驻连接并调用
        ///             Connect(connectionConfig)；临时连接和 Ping 失败后的重建也使用同一份配置副本。
        ///             若 TConnection 提供 static void RegisterBackupComponent()，初始化前会调用它注册备份组件。
        ///             poolConfig.backup.enabled 为 true 时，初始化成功后自动启动备份；
        ///             备份启动失败会关闭本次初始化的连接池并返回对应结果或抛出异常
        template <typename TConnection, typename TConfig>
        DbPoolResult init(const DbPoolConfig& poolConfig, const TConfig& connectionConfig)
        {
            static_assert(std::is_base_of<Connection, TConnection>::value,
                          "TConnection must derive from Sql::Connection");
            static_assert(std::is_constructible<TConnection, bool>::value,
                          "TConnection must be constructible from bool");
            Detail::RegisterBackupComponentIfAvailable<TConnection>();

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
            DbPoolResult result = initImpl(poolConfig, std::move(storedConfig), std::move(creator));
            if (result != DbPoolResult::Success || !poolConfig.backup.enabled)
            {
                return result;
            }

            DbPoolResult backupResult = DbPoolResult::Failed;
            try
            {
                backupResult = StartBackup(poolConfig.backup);
            }
            catch (...)
            {
                shutdown();
                throw;
            }
            if (backupResult != DbPoolResult::Success)
            {
                shutdown();
            }
            return backupResult;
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

        /// @brief      查询 SQL：先查连接池统一缓存，未命中再自动借出连接执行
        /// @param[in]  sql      完整 SQL
        /// @param[out] cacheHit 可选；true 表示直接命中统一缓存，false 表示未命中
        /// @return     查询结果；缓存未命中且无法获取连接时 status=NotConnected、ok=false，error 提供原因
        /// @note       统一缓存以 SQL 文本为键，只缓存成功的 SELECT 结果；结果集按行保存，所有条目合计最多
        ///             maxCachedRows 行（空结果条目按 1 行计），共享 LRU 与 cacheTtlSeconds 滑动过期：同一 SQL
        ///             仅在整组行均未过期时命中，命中会刷新整组行的时间；单个结果集超过容量时不缓存。
        ///             缓存未启用或 SQL 不是 SELECT 时直接执行数据库。由连接池借出的 Connection 成功的 SELECT
        ///             也会写入该缓存，成功的非 SELECT 语句会清空统一缓存。本接口不检查热点表；
        ///             缓存未命中时通过 GetConnection() 借出连接，执行
        ///             Connection::Query(sql) 后自动归还；没有空闲连接时不会等待或重试。
        ///             SELECT 不计入修改频率，成功写入且识别出目标表时会更新修改频率
        QueryResult Query(const std::string& sql, bool* cacheHit = nullptr);

        /// @brief      自动借出连接并执行不返回结果集的 SQL
        /// @param[in]  sql 完整 SQL
        /// @return     true 执行成功；false 无法获取连接或执行失败
        /// @note       内部自动借出并归还连接；没有空闲连接时不会等待。成功后清空统一缓存；
        ///             写入会在识别出目标表时计入修改频率。独立连接修改数据后仍需手动失效
        bool QueryNoReturn(const std::string& sql);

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
        /// @note       先停止备份任务，再停止并等待监控线程退出，释放空闲连接，清空等待队列，并调用
        ///             Connection::Close() 关闭仍存活的借出连接。关闭后这些连接立即失效，即使返回
        ///             ClosedWithBorrowed 也不能继续使用；对象内存在调用方释放最后一个 shared_ptr 后回收。
        ///             关闭后必须重新 init 才能再次借出连接
        DbPoolResult shutdown();

        /// @brief      设置（替换）备份组件
        /// @param[in]  component 备份组件；为空表示清除备份实现
        /// @note       适配组件加载时通常已自动注册；可在 init 之后调用本接口替换为自定义组件。
        ///             替换不会中断正在执行的备份任务，新组件在下一次 StartBackup() 时生效
        void SetBackupComponent(std::shared_ptr<DbPoolBackupBase> component);

        /// @brief      注册（或按驱动名称替换）数据库快照驱动
        /// @param[in]  driver 快照驱动；空指针会被忽略
        /// @note       驱动名称由 driver->Name() 提供，不区分大小写；同名驱动被新实例替换。
        ///             适配组件加载时通常已自动注册；也可通过本接口注入自定义驱动。
        ///             替换不会中断同一时刻正在执行的备份任务，新驱动在下一次查找时生效。
        void RegisterSnapshotDriver(std::shared_ptr<Detail::DbPoolSnapshotDriver> driver);

        /// @brief      按名称查找数据库快照驱动
        /// @param[in]  name 适配器名称，不区分大小写（sqlite / mysql / postgresql / sqlserver）
        /// @return     找到时返回驱动共享指针；未注册时返回空
        std::shared_ptr<Detail::DbPoolSnapshotDriver> GetSnapshotDriver(const std::string& name) const;

        /// @brief      移除数据库快照驱动
        /// @param[in]  name 适配器名称，不区分大小写
        /// @return     true 已移除；false 未注册该驱动
        /// @note       已持有该驱动共享指针的进行中备份仍可继续使用，后续备份不再找到它
        bool RemoveSnapshotDriver(const std::string& name);

        /// @brief      列出当前已注册的数据库快照驱动名称
        /// @return     去重后按字母排序的小写适配器名称
        std::vector<std::string> GetSnapshotDriverNames() const;

        /// @brief      设置同一源标识最多保留的数据库快照数量
        /// @param[in]  maxCount 最大保留数量；0 表示不按数量限制
        /// @note       仅作用于数据库快照，不影响文件备份。该值作为进程级上限，与单次备份配置的
        ///             DbPoolBackupConfig::maxBackups 同时非零时取较小值；清理发生在成功创建新快照后。
        void SetSnapshotMaxCount(std::size_t maxCount);

        /// @brief      设置数据库快照的保留时长
        /// @param[in]  seconds 保留秒数；0 表示不按时间清理
        /// @note       仅作用于数据库快照，不影响文件备份。成功创建新快照后，会清理同一源标识下
        ///             超过保留时长的历史快照；本次刚创建的快照始终保留。
        void SetSnapshotRetentionSeconds(unsigned int seconds);

        /// @brief      设置自动保存数据库快照的间隔
        /// @param[in]  seconds 两次自动快照之间的秒数；0 表示使用 StartBackup() 配置的 intervalSeconds
        /// @note       仅影响包含数据库快照的备份任务（DatabaseOnly / Both）；FileOnly 任务仍使用配置间隔。
        ///             Both 模式下文件备份与数据库快照作为一个备份操作使用同一调度间隔。
        ///             任务启动时会立即执行一次备份；运行期间修改本接口会唤醒等待中的任务并按新间隔重新调度。
        ///             该设置是进程级覆盖值，对之后启动的备份任务同样生效。
        void SetSnapshotIntervalSeconds(unsigned int seconds);

        /// @brief      启动备份任务
        /// @param[in]  config 备份配置；intervalSeconds 必须大于 0
        /// @return     Success 启动成功；InvalidParam 配置非法，或当前连接池无法由已注册备份组件处理；
        ///             AlreadyInitialized 备份任务已在运行；NotInitialized 连接池未初始化或已关闭；
        ///             Failed 备份线程创建失败
        /// @throw      std::runtime_error 当前进程未加载或未注册备份组件
        /// @note       启动后立即执行一次备份，之后按 intervalSeconds 周期执行；备份输出位置、保留策略以及
        ///             支持的连接类型由注册的 DbPoolBackupBase 实现决定。enabled 仅控制 init 时是否
        ///             自动启动，显式调用本接口总会启动
        DbPoolResult StartBackup(const DbPoolBackupConfig& config);

        /// @brief      停止备份任务
        /// @return     Success 已停止或原本未运行
        /// @note       会等待当前正在执行的备份完成后再返回
        DbPoolResult StopBackup();

        /// @brief      查询备份任务是否正在运行
        bool IsBackupRunning();

        /// @brief      获取备份状态快照
        DbPoolBackupStatus GetBackupStatus();

        /// @brief      按主键读取一行；热点表优先命中连接池统一缓存
        /// @param[in]  table      表名；必须是当前数据库中存在且带主键的表
        /// @param[in]  primaryKey 主键列与值，必须完整覆盖该表主键且值非 NULL，顺序不限
        /// @param[out] cacheHit   可选；true 表示本次直接命中缓存，false 表示未命中
        /// @return     查询结果；未命中时回源数据库，表为当前热点表时成功结果会写入统一缓存
        /// @note       本接口按主键条件生成 SELECT，并只在该表为当前热点表时读写统一缓存；与 DbPool::Query 或
        ///             借出连接使用相同 SQL 时共享同一条目。缓存未启用或表不是当前热点表时只执行数据库查询。
        ///             表无主键、表结构不存在、
        ///             主键字段不完整或主键值为 NULL 时返回 status=InvalidParam；连接池未初始化时返回
        ///             status=NotConnected。修改频率统计覆盖所有由本池管理的连接成功执行的
        ///             可识别表写入（含缓存写接口和借出连接），独立连接修改数据后需调用
        ///             InvalidateCachedTable()
        QueryResult SelectCachedRow(const std::string& table, const std::vector<DbFieldValue>& primaryKey,
                                    bool* cacheHit = nullptr);

        /// @brief      插入一行并写穿数据库
        /// @param[in]  table  表名；必须是带主键的表
        /// @param[in]  fields 列名与列值列表
        /// @return     Connection::Insert() 的返回值；成功后清除该表缓存并记录一次修改
        /// @note       缓存未启用时只执行数据库写入；本接口要求表存在主键，无主键时应使用常规 Connection 接口
        DbResult InsertCachedRow(const std::string& table, const std::vector<DbFieldValue>& fields);

        /// @brief      按主键更新一行并写穿数据库
        /// @param[in]  table      表名；必须是带主键的表
        /// @param[in]  fields     列名与新值列表
        /// @param[in]  primaryKey 主键列与值，必须完整覆盖主键且值非 NULL
        /// @return     Connection::Update() 的返回值；成功后清除该表缓存并记录一次修改
        /// @note       缓存未启用时只执行数据库写入
        DbResult UpdateCachedRow(const std::string& table, const std::vector<DbFieldValue>& fields,
                                 const std::vector<DbFieldValue>& primaryKey);

        /// @brief      按主键删除一行并写穿数据库
        /// @param[in]  table      表名；必须是带主键的表
        /// @param[in]  primaryKey 主键列与值，必须完整覆盖主键且值非 NULL
        /// @return     Connection::DeleteWhere() 的返回值；成功后清除该表缓存并记录一次修改
        /// @note       缓存未启用时只执行数据库写入
        DbResult DeleteCachedRow(const std::string& table, const std::vector<DbFieldValue>& primaryKey);

        /// @brief      清除指定表的缓存行（不重置修改频率统计）
        /// @note       清空整个统一缓存（不重置修改频率统计）。缓存按 SQL 文本存储，无法只清除指定表的条目；
        ///             独立创建的 Connection、外部进程直接写库或切换后端后应调用本接口，
        ///             由本连接池借出的 Connection 成功写入时会自动清空缓存
        void InvalidateCachedTable(const std::string& table);

        /// @brief      清空全部缓存行和修改频率统计
        void ClearCache();

    private:
        /// @brief 禁止外部构造单例
        DbPool();

        /// @brief 禁止外部析构单例；析构时停止备份并关闭仍存活的空闲与借出连接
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

        /// @brief 统一缓存与修改频率统计的内部状态
        struct CacheState;

        /// @brief 应用缓存配置并清空缓存与修改频率统计（由 initImpl 在连接池锁内调用）
        void ConfigureCacheState(const DbPoolCacheConfig& config);

        /// @brief 将借出连接成功执行的查询结果写入统一缓存或清空缓存
        void RecordConnectionQuery(const std::string& sql, const QueryResult& result);

        /// @brief 借出连接成功执行原始 SQL 后清空缓存，并在可识别目标表时计入修改频率
        void RecordConnectionWrite(const std::string& sql);

        /// @brief 借出连接通过已知表名的 DML 接口成功写入后清空统一缓存并更新修改频率
        void RecordConnectionTableWrite(const std::string& table);

        /// @brief 备份线程主循环：立即备份一次，之后按间隔周期备份
        void BackupLoop(DbPoolBackupConfig config, DbPoolBackupSource source,
                        std::shared_ptr<DbPoolBackupBase> component, std::string componentName);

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
        std::mutex backupMutex_;                                 ///< 保护备份组件、状态与停止标志
        std::mutex backupLifecycleMutex_;                        ///< 串行化备份的启动与停止
        std::shared_ptr<DbPoolBackupBase> backupComponent_;      ///< 当前备份组件
        DbPoolBackupStatus backupStatus_;                        ///< 最近一次备份结果
        std::thread backupThread_;                               ///< 备份线程
        std::condition_variable backupCv_;                       ///< 唤醒备份线程退出等待
        bool backupStop_ = false;                                ///< 备份线程停止标志
        bool backupRunning_ = false;                             ///< 备份任务是否正在运行
        unsigned int snapshotIntervalOverrideSeconds_ = 0;       ///< 快照自动保存间隔覆盖值；0 使用配置值
        unsigned long long snapshotIntervalRevision_ = 0;        ///< 调度间隔版本；运行中修改后重新调度
        bool shuttingDown_ = false;                              ///< shutdown 正在执行，阻止新的备份启动
        std::unique_ptr<CacheState> cacheState_;                 ///< 统一缓存与修改频率状态
    };
} // namespace Sql
