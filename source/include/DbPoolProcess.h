/// @file        source/include/DbPoolProcess.h
/// @brief       连接池内部子进程执行工具
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace Sql::Detail
{
    /// @brief 子进程执行结果
    struct ProcessResult
    {
        bool started = false; ///< 是否成功启动
        int exitCode = -1;    ///< 进程退出码；启动或等待失败时为 -1
        std::string output;   ///< 合并 stdout / stderr 并去掉首尾空白后的内容
        std::string error;    ///< 创建日志、启动或等待进程失败的原因
    };

    /// @brief      在当前进程环境基础上追加/覆盖环境变量，启动子进程并等待退出
    /// @param[in]  executable           可执行文件名或路径
    /// @param[in]  arguments            参数列表（不含 argv[0]）
    /// @param[in]  environmentOverrides 追加或覆盖的环境变量
    /// @param[in]  logPath              stdout/stderr 合并日志路径；函数负责创建并清理该文件
    /// @return     子进程启动、退出码和日志输出
    ProcessResult RunProcess(const std::string& executable, const std::vector<std::string>& arguments,
                             const std::vector<std::pair<std::string, std::string>>& environmentOverrides,
                             const std::filesystem::path& logPath);
} // namespace Sql::Detail
