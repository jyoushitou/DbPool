/// @file        Common/include/DbPoolBackup.h
/// @brief       通用备份配置、状态与备份组件基类
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <any>
#include <cstddef>
#include <string>

namespace Sql
{
    /// @brief 连接池备份配置
    /// @details enabled 默认 false，即备份默认关闭；init 成功后仅在 enabled 为 true 时自动启动。
    ///          也可显式调用 DbPool::StartBackup() 启动备份，此时忽略 enabled 字段。
    struct DbPoolBackupConfig
    {
        bool enabled = false;                 ///< init 成功后是否自动启动备份；默认关闭
        std::string backupDirectory;          ///< 备份输出目录；具体含义由备份组件解释
        unsigned int intervalSeconds = 3600;  ///< 自动备份间隔（秒），必须大于 0
        std::size_t maxBackups = 10;          ///< 最多保留的备份数量；0 表示不清理，具体含义由备份组件解释
    };

    /// @brief 备份运行状态
    struct DbPoolBackupStatus
    {
        bool running = false;             ///< 备份任务是否正在运行
        bool lastSucceeded = false;       ///< 最近一次备份是否成功；尚未执行过备份时为 false
        std::string component;            ///< 执行备份的组件名称；尚未启动过备份时为空
        std::string lastError;            ///< 最近一次备份的失败原因；成功时为空
        std::string lastBackupOutput;     ///< 最近一次成功备份的输出位置；尚未成功时为空
    };

    /// @class       DbPoolBackupBase
    /// @brief       连接池备份组件基类
    /// @details     DbPool 负责周期调度、互斥、状态和后台线程；本基类负责文件型备份的通用流程：创建输出目录、
    ///              生成 UTC 时间戳备份文件名、备份失败时清理半成品、按 maxBackups 清理历史备份。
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

        /// @brief      根据当前连接池保存的后端配置解析备份源，由派生类实现
        /// @param[in]  connectionConfig 连接池保存的完整后端连接配置副本
        /// @param[out] source 备份源文件路径，原样传给 Backup()
        /// @param[out] error 失败原因
        /// @return     true 成功；false 当前连接池不支持该组件的备份
        virtual bool ResolveSource(const std::any& connectionConfig, std::string& source,
                                   std::string& error) = 0;

        /// @brief      执行一次文件备份：准备目录和文件名、调用 BackupToFile()、清理失败产物并执行保留策略
        /// @param[in]  source ResolveSource() 返回的源文件路径
        /// @param[in]  config 备份配置
        /// @param[out] output 成功时返回生成的备份文件路径
        /// @param[out] error  失败原因
        /// @return     true 成功；false 失败
        virtual bool Backup(const std::string& source, const DbPoolBackupConfig& config, std::string& output,
                            std::string& error) final;

    protected:
        /// @brief      将源文件内容写入目标备份文件，由派生类实现
        /// @param[in]  source      源文件路径
        /// @param[in]  destination 尚未创建的备份文件路径
        /// @param[out] error       失败原因
        /// @return     true 成功；false 失败
        virtual bool BackupToFile(const std::string& source, const std::string& destination,
                                  std::string& error) = 0;

    private:
        std::string name_; ///< 组件名称
    };
} // namespace Sql
