/// @file        SQLServer/include/SQLServer_Backup.h
/// @brief       SQL Server 备份组件
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <any>
#include <string>

#include "DbPoolBackup.h"

namespace Sql::SQLServer
{
    /// @class       SQLServerBackupComponent
    /// @brief       SQL Server 逻辑备份组件：生成包含结构、数据、索引与同引擎对象的 T-SQL 脚本
    /// @details     继承 DbPoolBackupBase，复用目录创建、时间戳命名、失败清理和保留策略；
    ///              BackupToFile() 通过快照驱动在一致性事务中读取表、数据与数据库对象并写入 SQL 文件。
    /// @note        文件可使用 sqlcmd 或 SSMS 在目标数据库执行；适配组件加载时自动注册该组件。
    class SQLServerBackupComponent final : public DbPoolBackupBase
    {
    public:
        /// @brief 构造 SQL Server 备份组件，组件名称为 "sqlserver"
        SQLServerBackupComponent();

        /// @brief 从连接池保存的 SQL Server 配置解析备份源
        /// @param[in]  connectionConfig 连接池保存的 Sql::SQLServer::Config 副本
        /// @param[out] source 备份源结构（Database 类型，携带 SQL Server 配置快照）
        /// @param[out] error 失败原因
        /// @return true 成功；false 当前连接池不是 SQL Server 或缺少数据库/连接串
        bool ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                           std::string& error) override;

    protected:
        /// @brief 将当前数据库导出为可执行的 T-SQL 备份脚本
        bool BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                          std::string& error) override;
    };
} // namespace Sql::SQLServer
