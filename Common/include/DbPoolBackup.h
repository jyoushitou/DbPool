/// @file        Common/include/DbPoolBackup.h
/// @brief       通用备份配置、状态与备份组件基类
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <any>
#include <cstddef>
#include <string>
#include <vector>

namespace Sql
{
    /// @brief 备份源类型
    enum class DbPoolBackupSourceType
    {
        None,     ///< 尚未解析
        File,     ///< 文件型备份源，identifier 为源文件路径
        Database  ///< 数据库型备份源，identifier 为备份命名使用的源标识
    };

    /// @brief 备份源描述
    /// @details File 的 identifier 为源文件路径，默认备份目录使用其父目录；
    ///          Database 的 identifier 为文件名安全的源标识，默认备份目录为当前目录；
    ///          connectionConfig 保存后端连接配置快照，供需要连接信息的组件使用。
    struct DbPoolBackupSource
    {
        DbPoolBackupSourceType type = DbPoolBackupSourceType::None; ///< 备份源类型
        std::string identifier; ///< 文件路径或用于备份命名与保留策略的源标识
        std::any connectionConfig; ///< 后端配置快照；文件型组件可为空
    };

    /// @brief 备份形式
    enum class DbPoolBackupMode
    {
        FileOnly = 0,    ///< 仅生成备份文件（默认，保持原有行为）
        DatabaseOnly = 1, ///< 仅将整库快照写入独立目标数据源
        Both = 2         ///< 同时生成备份文件和独立目标数据源快照
    };

    /// @brief 连接池备份配置
    /// @details enabled 默认 false，即备份默认关闭；init 成功后仅在 enabled 为 true 时自动启动。
    ///          也可显式调用 DbPool::StartBackup() 启动备份，此时忽略 enabled 字段。
    ///          mode 为 FileOnly 时只使用 backupDirectory 与 maxBackups；为 DatabaseOnly 或 Both 时
    ///          还必须提供 targetDatabaseType 与 targetConnectionConfig。maxBackups 同时约束同源的
    ///          历史备份文件和历史数据库快照。
    struct DbPoolBackupConfig
    {
        bool enabled = false;                 ///< init 成功后是否自动启动备份；默认关闭
        std::string backupDirectory;          ///< 备份输出目录；具体含义由备份组件解释
        unsigned int intervalSeconds = 3600;  ///< 自动备份间隔（秒），必须大于 0
        std::size_t maxBackups = 10;          ///< 最多保留的备份数量；0 表示不清理，具体含义由备份组件解释
        DbPoolBackupMode mode = DbPoolBackupMode::FileOnly; ///< 文件备份、数据库快照或两者同时执行
        std::string targetDatabaseType; ///< 快照目标适配器名称：sqlite / mysql / postgresql / sqlserver
        std::any targetConnectionConfig; ///< 目标数据源连接配置（对应适配器的 Config 类型）
    };

    /// @brief 一次备份的详细输出
    struct DbPoolBackupReport
    {
        std::string fileOutput;     ///< 成功的备份文件路径；未执行文件备份或文件备份失败时为空
        std::string databaseOutput; ///< 成功的快照输出：目标数据库名，SQLite 为快照文件路径
        std::vector<std::string> warnings; ///< 未阻断备份的告警，例如跨引擎跳过的数据库专属对象
    };

    /// @brief 备份运行状态
    struct DbPoolBackupStatus
    {
        bool running = false;             ///< 备份任务是否正在运行
        bool lastSucceeded = false;       ///< 最近一次备份是否成功；尚未执行过备份时为 false
        std::string component;            ///< 执行备份的组件名称；尚未启动过备份时为空
        std::string lastError;            ///< 最近一次备份的失败原因；成功时为空
        std::string lastBackupOutput;     ///< 最近一次备份的主输出；文件优先，其次数据库快照
        std::string lastFileOutput;       ///< 最近一次运行的备份文件输出；未生成时为空
        std::string lastDatabaseOutput;   ///< 最近一次运行的数据库快照输出；未生成时为空
        std::vector<std::string> lastWarnings; ///< 最近一次运行的告警列表
    };

    /// @class       DbPoolBackupBase
    /// @brief       连接池备份组件基类
    /// @details     DbPool 负责周期调度、互斥、状态和后台线程；本基类负责文件输出型备份的通用流程：创建输出目录、
    ///              生成本地时间戳备份文件名、备份失败时清理半成品、按 maxBackups 清理历史备份。
    ///              派生类实现 ResolveSource() 和 BackupToFile()，并在构造时提供组件名称。
    class DbPoolBackupBase
    {
    public:
        virtual ~DbPoolBackupBase() = default;

        /// @brief      构造备份组件基类
        /// @param[in]  name 组件名称，作为 Name() 的返回值
        explicit DbPoolBackupBase(std::string name);

        /// @brief      返回构造时指定的组件名称
        std::string Name() const;

        /// @brief      根据当前连接池保存的后端配置解析备份源结构，由派生类实现
        /// @param[in]  connectionConfig 连接池保存的完整后端连接配置副本
        /// @param[out] source 备份源结构，原样传给 Backup()
        /// @param[out] error 失败原因
        /// @return     true 成功；false 当前连接池不支持该组件的备份
        virtual bool ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                                   std::string& error) = 0;

        /// @brief      执行一次备份：按 config.mode 运行文件备份、数据库快照或两者
        /// @param[in]  source ResolveSource() 返回的备份源结构
        /// @param[in]  config 备份配置
        /// @param[out] output 兼容旧接口的主输出：文件优先，其次数据库快照；失败时为空
        /// @param[out] error  失败原因
        /// @return     true 成功；false 失败
        virtual bool Backup(const DbPoolBackupSource& source, const DbPoolBackupConfig& config, std::string& output,
                            std::string& error) final;

        /// @brief      执行一次备份并返回文件、数据库快照与告警的完整结果
        /// @param[in]  source ResolveSource() 返回的备份源结构
        /// @param[in]  config 备份配置
        /// @param[out] report 本次备份的详细结果；Both 模式下某一形式失败时，另一种形式成功的输出仍会保留
        /// @param[out] error  失败原因
        /// @return     true 配置要求的所有形式都成功；false 至少一种形式失败
        virtual bool Backup(const DbPoolBackupSource& source, const DbPoolBackupConfig& config,
                            DbPoolBackupReport& report, std::string& error) final;

    protected:
        /// @brief      将数据库名等源名称转换为适合备份文件名的标识
        /// @details    将控制字符及 Windows 文件名非法字符替换为 `_`，末尾空格和点也替换为 `_`；
        ///             为空或为 `.` / `..` 时返回 `database`
        static std::string SanitizeSourceName(const std::string& name);

        /// @brief      将备份源内容写入目标备份文件，由派生类实现
        /// @param[in]  source      备份源结构
        /// @param[in]  destination 尚未创建的备份文件路径
        /// @param[out] error       失败原因
        /// @return     true 成功；false 失败
        virtual bool BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                                  std::string& error) = 0;

        /// @brief      将当前数据库复制到独立目标数据源，由派生类按需覆盖
        /// @param[in]  source   备份源结构
        /// @param[in]  config   备份配置（含目标类型、目标连接与保留策略）
        /// @param[out] output   成功时返回目标数据库名；SQLite 目标返回快照文件路径
        /// @param[out] warnings 未阻断备份的告警
        /// @param[out] error    失败原因
        /// @return     true 成功；false 失败
        /// @note       默认实现调用通用快照引擎，并按 Name() 查找源适配器驱动；内置组件均已提供驱动。
        virtual bool BackupToDatabase(const DbPoolBackupSource& source, const DbPoolBackupConfig& config,
                                      std::string& output, std::vector<std::string>& warnings, std::string& error);

    private:
        /// @brief      执行文件备份流程，由 Backup() 在需要文件输出时调用
        bool BackupFile(const DbPoolBackupSource& source, const DbPoolBackupConfig& config, std::string& output,
                        std::string& error);

        std::string name_; ///< 组件名称
    };
} // namespace Sql
