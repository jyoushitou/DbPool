/// @file        source/source/DbPoolBackup.cpp
/// @brief       通用数据库连接池的备份调度、组件管理与状态实现
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#include "DbPool.h"

#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "Utils.h"

namespace Sql
{
    /// @brief 设置（替换）备份组件
    void DbPool::SetBackupComponent(std::shared_ptr<DbPoolBackupBase> component)
    {
        std::lock_guard<std::mutex> lock(backupMutex_);
        backupComponent_ = std::move(component);
    }

    /// @brief 设置自动数据库快照间隔，并唤醒运行中的备份任务重新调度
    void DbPool::SetSnapshotIntervalSeconds(unsigned int seconds)
    {
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            snapshotIntervalOverrideSeconds_ = seconds;
            ++snapshotIntervalRevision_;
        }
        backupCv_.notify_all();
    }

    /// @brief 启动备份任务；未注册备份组件时抛出异常
    DbPoolResult DbPool::StartBackup(const DbPoolBackupConfig& config)
    {
        std::shared_ptr<DbPoolBackupBase> component;
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            component = backupComponent_;
        }
        if (!component)
        {
            throw std::runtime_error("备份不可用：当前进程未加载或未注册备份组件");
        }
        if (config.intervalSeconds == 0)
        {
            Utils::Out::Release::outErr("备份配置非法：备份间隔必须大于 0");
            return DbPoolResult::InvalidParam;
        }
        const int modeValue = static_cast<int>(config.mode);
        if (modeValue < static_cast<int>(DbPoolBackupMode::FileOnly) ||
            modeValue > static_cast<int>(DbPoolBackupMode::Both))
        {
            Utils::Out::Release::outErr("备份配置非法：备份形式无效");
            return DbPoolResult::InvalidParam;
        }
        const bool databaseMode =
            config.mode == DbPoolBackupMode::DatabaseOnly || config.mode == DbPoolBackupMode::Both;
        if (databaseMode)
        {
            if (config.targetDatabaseType.empty())
            {
                Utils::Out::Release::outErr("备份配置非法：数据库快照必须指定目标数据库类型");
                return DbPoolResult::InvalidParam;
            }
            if (!config.targetConnectionConfig.has_value())
            {
                Utils::Out::Release::outErr("备份配置非法：数据库快照必须提供目标数据库连接配置");
                return DbPoolResult::InvalidParam;
            }
        }

        std::string componentName;
        try
        {
            componentName = component->Name();
        }
        catch (const std::exception& ex)
        {
            Utils::Out::Release::outErr(std::string("获取备份组件名称失败：") + ex.what());
            return DbPoolResult::Failed;
        }
        catch (...)
        {
            Utils::Out::Release::outErr("获取备份组件名称时发生未知异常");
            return DbPoolResult::Failed;
        }

        // 串行化启动/停止，保证备份线程和运行状态一致
        std::lock_guard<std::mutex> lifecycleLock(backupLifecycleMutex_);

        std::any connectionConfigSnapshot;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!connectionCreator_ || shuttingDown_)
            {
                return DbPoolResult::NotInitialized;
            }
            connectionConfigSnapshot = connectionConfig_;
        }

        // 由备份组件根据当前连接池配置解析备份源
        DbPoolBackupSource source;
        std::string error;
        bool resolved = false;
        try
        {
            resolved = component->ResolveSource(connectionConfigSnapshot, source, error);
        }
        catch (const std::exception& ex)
        {
            error = ex.what();
        }
        catch (...)
        {
            error = "解析备份源时发生未知异常";
        }
        if (!resolved)
        {
            Utils::Out::Release::outErr("无法启动备份：" +
                                        (error.empty() ? "当前连接池不受已注册备份组件支持" : error));
            return DbPoolResult::InvalidParam;
        }

        // 最终启动前重新确认连接池状态，避免与 shutdown 竞争
        {
            std::lock_guard<std::mutex> poolLock(mutex_);
            if (!connectionCreator_ || shuttingDown_)
            {
                return DbPoolResult::NotInitialized;
            }
            std::lock_guard<std::mutex> backupLock(backupMutex_);
            if (backupRunning_)
            {
                Utils::Out::Release::outErr("备份任务已经在运行，请先停止");
                return DbPoolResult::AlreadyInitialized;
            }
            if (backupThread_.joinable())
            {
                // 上一次备份线程已结束且不再使用任何锁，回收其线程资源
                backupThread_.join();
            }

            backupStatus_ = DbPoolBackupStatus{};
            backupStatus_.component = componentName;
            backupStop_ = false;
            backupRunning_ = true;
            try
            {
                backupThread_ = std::thread(&DbPool::BackupLoop, this, config, std::move(source),
                                            std::move(component), componentName);
            }
            catch (const std::exception& ex)
            {
                backupRunning_ = false;
                backupStatus_ = DbPoolBackupStatus{};
                Utils::Out::Release::outErr(std::string("启动备份线程失败：") + ex.what());
                return DbPoolResult::Failed;
            }
        }
        Utils::Out::Release::outMsg("备份任务已启动");
        return DbPoolResult::Success;
    }

    /// @brief 停止备份任务并等待当前备份完成
    DbPoolResult DbPool::StopBackup()
    {
        std::lock_guard<std::mutex> lifecycleLock(backupLifecycleMutex_);
        std::thread threadToJoin;
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            backupStop_ = true;
            backupCv_.notify_all();
            if (backupThread_.joinable())
            {
                threadToJoin = std::move(backupThread_);
            }
        }
        if (threadToJoin.joinable())
        {
            threadToJoin.join();
        }
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            backupRunning_ = false;
        }
        return DbPoolResult::Success;
    }

    /// @brief 读取备份任务是否正在运行
    bool DbPool::IsBackupRunning()
    {
        std::lock_guard<std::mutex> lock(backupMutex_);
        return backupRunning_;
    }

    /// @brief 获取备份状态快照
    DbPoolBackupStatus DbPool::GetBackupStatus()
    {
        std::lock_guard<std::mutex> lock(backupMutex_);
        DbPoolBackupStatus status = backupStatus_;
        status.running = backupRunning_;
        return status;
    }

    /// @brief 立即备份一次，之后按配置间隔周期备份，直到收到停止请求
    void DbPool::BackupLoop(DbPoolBackupConfig config, DbPoolBackupSource source,
                            std::shared_ptr<DbPoolBackupBase> component, std::string componentName)
    {
        const bool snapshotMode = config.mode == DbPoolBackupMode::DatabaseOnly ||
                                  config.mode == DbPoolBackupMode::Both;
        const auto effectiveIntervalSeconds = [this, &config, snapshotMode]() -> unsigned int
        {
            if (snapshotMode && snapshotIntervalOverrideSeconds_ > 0)
            {
                return snapshotIntervalOverrideSeconds_;
            }
            return config.intervalSeconds;
        };
        while (true)
        {
            {
                std::lock_guard<std::mutex> lock(backupMutex_);
                if (backupStop_)
                {
                    break;
                }
            }

            DbPoolBackupReport report;
            std::string error;
            bool succeeded = false;
            try
            {
                succeeded = component->Backup(source, config, report, error);
            }
            catch (const std::exception& ex)
            {
                error = ex.what();
            }
            catch (...)
            {
                error = "备份过程中发生未知异常";
            }

            const std::string failure = error.empty() ? std::string("未知错误") : error;
            {
                std::lock_guard<std::mutex> lock(backupMutex_);
                backupStatus_.lastSucceeded = succeeded;
                backupStatus_.lastError = succeeded ? std::string() : failure;
                backupStatus_.lastFileOutput = report.fileOutput;
                backupStatus_.lastDatabaseOutput = report.databaseOutput;
                backupStatus_.lastWarnings = report.warnings;
                if (!report.fileOutput.empty())
                {
                    backupStatus_.lastBackupOutput = report.fileOutput;
                }
                else if (!report.databaseOutput.empty())
                {
                    backupStatus_.lastBackupOutput = report.databaseOutput;
                }
                else
                {
                    backupStatus_.lastBackupOutput.clear();
                }
            }
            for (const std::string& warning : report.warnings)
            {
                Utils::Out::Release::outWarn(componentName + " 备份告警：" + warning);
            }
            if (succeeded)
            {
                std::string outputs;
                if (!report.fileOutput.empty())
                {
                    outputs = "文件=" + report.fileOutput;
                }
                if (!report.databaseOutput.empty())
                {
                    if (!outputs.empty())
                    {
                        outputs += "；";
                    }
                    outputs += "数据库=" + report.databaseOutput;
                }
                if (outputs.empty())
                {
                    outputs = "无输出";
                }
                Utils::Out::Release::outMsg(componentName + " 备份成功：" + outputs);
            }
            else
            {
                Utils::Out::Release::outErr(componentName + " 备份失败：" + failure);
            }

            std::unique_lock<std::mutex> lock(backupMutex_);
            bool stopped = false;
            while (!backupStop_)
            {
                const unsigned long long revision =
                    snapshotMode ? snapshotIntervalRevision_ : 0;
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::seconds(effectiveIntervalSeconds());
                bool intervalChanged = false;
                while (!backupStop_)
                {
                    const std::cv_status waitStatus = backupCv_.wait_until(lock, deadline);
                    if (backupStop_)
                    {
                        break;
                    }
                    if (snapshotMode && snapshotIntervalRevision_ != revision)
                    {
                        intervalChanged = true;
                        break;
                    }
                    if (waitStatus == std::cv_status::timeout)
                    {
                        break;
                    }
                }
                if (backupStop_)
                {
                    stopped = true;
                    break;
                }
                if (!intervalChanged)
                {
                    break;
                }
            }
            if (stopped)
            {
                break;
            }
        }

        std::lock_guard<std::mutex> lock(backupMutex_);
        backupRunning_ = false;
    }

} // namespace Sql
