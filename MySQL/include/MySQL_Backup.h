/// @file        MySQL/include/MySQL_Backup.h
/// @brief       MySQL 备份组件
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <any>
#include <string>

#include "DbPoolBackup.h"

namespace Sql::MySQL
{
    /// @class       MySQLBackupComponent
    /// @brief       MySQL 逻辑备份组件（mysqldump）
    /// @details     继承 DbPoolBackupBase，复用目录创建、时间戳命名、失败清理和保留策略；
    ///              ResolveSource() 校验 MySQL 连接配置并生成 Database 类型备份源（携带连接配置快照），
    ///              BackupToFile() 调用 mysqldump 将当前数据库导出为 SQL 文件。
    /// @note        适配组件加载时自动注册该组件，也可通过 DbPool::SetBackupComponent() 注入；
    ///              备份时要求 mysqldump 在 PATH 中，或通过 MySQL::Config::mysqldumpPath 指定可执行文件。
    class MySQLBackupComponent final : public DbPoolBackupBase
    {
    public:
        /// @brief 构造 MySQL 备份组件，组件名称为 "mysql"
        MySQLBackupComponent();

        /// @brief 从连接池保存的 MySQL 配置解析备份源
        /// @param[in]  connectionConfig 连接池保存的 Sql::MySQL::Config 副本
        /// @param[out] source 备份源结构（Database 类型，identifier 为用于文件命名的数据库标识，
        ///                    connectionConfig 保存 MySQL 配置快照）
        /// @param[out] error 失败原因
        /// @return true 成功；false 当前连接池不是 MySQL 或数据库名为空
        bool ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                           std::string& error) override;

    protected:
        /// @brief 使用 mysqldump 将当前数据库导出到目标文件
        bool BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                          std::string& error) override;
    };
} // namespace Sql::MySQL
