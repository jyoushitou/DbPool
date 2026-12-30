/// @file        PostgreSQL/include/PostgreSQL_Backup.h
/// @brief       PostgreSQL 备份组件
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <any>
#include <string>

#include "DbPoolBackup.h"

namespace Sql::PostgreSQL
{
    /// @class       PostgreSQLBackupComponent
    /// @brief       PostgreSQL 逻辑备份组件（pg_dump）
    /// @details     继承 DbPoolBackupBase，复用目录创建、时间戳命名、失败清理和保留策略；
    ///              ResolveSource() 校验 PostgreSQL 连接配置并生成 Database 类型备份源（携带连接配置快照），
    ///              BackupToFile() 调用 pg_dump 将当前数据库导出为 plain SQL 文件。
    /// @note        适配组件加载时自动注册该组件，也可通过 DbPool::SetBackupComponent() 注入；
    ///              备份时要求 pg_dump 在 PATH 中，或通过 PostgreSQL::Config::pgDumpPath 指定可执行文件。
    class PostgreSQLBackupComponent final : public DbPoolBackupBase
    {
    public:
        /// @brief 构造 PostgreSQL 备份组件，组件名称为 "postgresql"
        PostgreSQLBackupComponent();

        /// @brief 从连接池保存的 PostgreSQL 配置解析备份源
        /// @param[in]  connectionConfig 连接池保存的 Sql::PostgreSQL::Config 副本
        /// @param[out] source 备份源结构（Database 类型，identifier 为用于文件命名的数据库标识，
        ///                    connectionConfig 保存 PostgreSQL 配置快照）
        /// @param[out] error 失败原因
        /// @return true 成功；false 当前连接池不是 PostgreSQL 或数据库名为空
        bool ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                           std::string& error) override;

    protected:
        /// @brief 使用 pg_dump 将当前数据库导出到目标文件
        bool BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                          std::string& error) override;
    };
} // namespace Sql::PostgreSQL
