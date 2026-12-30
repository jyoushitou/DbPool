/// @file        SQLite/include/SQLite_Backup.h
/// @brief       SQLite 备份组件
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <any>
#include <string>

#include "DbPoolBackup.h"

namespace Sql::SQLite
{
    /// @class       SQLiteBackupComponent
    /// @brief       SQLite 备份组件
    /// @details     继承 DbPoolBackupBase，复用目录创建、时间戳命名、失败清理和保留策略；
    ///              ResolveSource() 解析 SQLite 文件数据库路径，BackupToFile() 使用 SQLite 在线备份 API。
    /// @note        SQLite 适配组件加载时自动注册该组件，也可通过 DbPool::SetBackupComponent() 注入。
    class SQLiteBackupComponent final : public DbPoolBackupBase
    {
    public:
        /// @brief 构造 SQLite 备份组件，组件名称为 "sqlite"
        SQLiteBackupComponent();

        /// @brief 从连接池保存的 SQLite 配置解析备份源
        /// @param[in] connectionConfig 连接池保存的 Sql::SQLite::Config 副本
        /// @param[out] source 备份源结构（File 类型，identifier 为 SQLite 数据库文件路径）
        /// @param[out] error 失败原因
        /// @return true 成功；false 当前连接池不是 SQLite 文件数据库
        bool ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                           std::string& error) override;

    protected:
        /// @brief 使用 SQLite 在线备份 API 将源数据库复制到目标文件
        bool BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                          std::string& error) override;
    };
} // namespace Sql::SQLite
