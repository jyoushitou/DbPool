/// @file        SQLServer/source/SQLServer_Snapshot.h
/// @brief       SQL Server 数据库快照驱动的内部构造入口
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <memory>

#include "DbPoolSnapshot.h"

namespace Sql::SQLServer
{
    /// @brief 创建 SQL Server 快照驱动实例
    std::shared_ptr<Detail::DbPoolSnapshotDriver> CreateSnapshotDriver();
} // namespace Sql::SQLServer
