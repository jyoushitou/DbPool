/// @file        Common/source/DbPoolBackupBase.cpp
/// @brief       文件型备份组件基类实现
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPoolBackup.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "Utils.h"

namespace Sql
{
    namespace
    {
        namespace fs = std::filesystem;

        /// @brief 使用 Utils 当前时间生成备份文件名时间戳，格式为 YYYYMMDD-HHMMSS-mmm（本地时间）
        bool BackupTimestamp(std::string& timestamp, std::string& error)
        {
            const std::string now = Utils::Time::getNowtimeMs();
            if (now.size() < 23 || now[4] != '-' || now[7] != '-' || now[10] != ' ' || now[13] != ':' ||
                now[16] != ':' || now[19] != '.')
            {
                error = "获取当前时间失败";
                return false;
            }
            timestamp = now.substr(0, 4) + now.substr(5, 2) + now.substr(8, 2) + "-" + now.substr(11, 2) +
                        now.substr(14, 2) + now.substr(17, 2) + "-" + now.substr(20, 3);
            return true;
        }

        /// @brief 只清理由本基类生成、且属于指定源数据库的备份文件
        std::string BackupFilePrefix(const fs::path& sourcePath)
        {
            return sourcePath.filename().u8string() + ".backup-";
        }

        /// @brief 在目标目录生成带本地时间戳的唯一备份文件路径
        bool BuildBackupPath(const fs::path& sourcePath, const fs::path& directory, fs::path& destination,
                             std::string& error)
        {
            const std::string prefix = BackupFilePrefix(sourcePath);
            std::string timestamp;
            if (!BackupTimestamp(timestamp, error))
            {
                return false;
            }
            for (int index = 0; index < 1000; ++index)
            {
                std::string name = prefix + timestamp;
                if (index > 0)
                {
                    name += "-" + std::to_string(index);
                }
                name += ".bak";
                try
                {
                    fs::path candidate = directory / fs::u8path(name);
                    std::error_code checkError;
                    const bool exists = fs::exists(candidate, checkError);
                    if (checkError)
                    {
                        error = "检查备份文件是否存在时失败：" + checkError.message();
                        return false;
                    }
                    if (!exists)
                    {
                        destination = std::move(candidate);
                        return true;
                    }
                }
                catch (const std::exception& ex)
                {
                    error = std::string("生成备份文件路径失败：") + ex.what();
                    return false;
                }
            }
            error = "无法生成唯一的备份文件名";
            return false;
        }

        /// @brief 按 maxBackups 清理本基类生成的旧备份；0 表示不清理
        void RemoveOldBackups(const fs::path& directory, const fs::path& sourcePath, std::size_t maxBackups)
        {
            if (maxBackups == 0)
            {
                return;
            }

            const std::string prefix = BackupFilePrefix(sourcePath);
            const std::string suffix = ".bak";
            std::vector<fs::path> backups;
            std::error_code scanError;
            for (fs::directory_iterator it(directory, scanError), end; !scanError && it != end;
                 it.increment(scanError))
            {
                std::error_code fileError;
                if (!it->is_regular_file(fileError))
                {
                    continue;
                }
                const std::string name = it->path().filename().u8string();
                if (name.size() >= prefix.size() + suffix.size() && name.compare(0, prefix.size(), prefix) == 0 &&
                    name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
                {
                    backups.push_back(it->path());
                }
            }
            if (scanError)
            {
                Utils::Out::Release::outWarn("扫描备份目录失败：" + scanError.message());
                return;
            }

            std::sort(backups.begin(), backups.end());
            while (backups.size() > maxBackups)
            {
                std::error_code removeError;
                fs::remove(backups.front(), removeError);
                if (removeError)
                {
                    Utils::Out::Release::outWarn("删除旧备份失败：" + backups.front().u8string() + "：" +
                                                 removeError.message());
                    break;
                }
                backups.erase(backups.begin());
            }
        }
    } // namespace

    /// @brief 保存组件名称
    DbPoolBackupBase::DbPoolBackupBase(std::string name) : name_(std::move(name))
    {
    }

    /// @brief 返回构造时指定的组件名称
    std::string DbPoolBackupBase::Name() const
    {
        return name_;
    }

    std::string DbPoolBackupBase::SanitizeSourceName(const std::string& name)
    {
        std::string label;
        label.reserve(name.size());
        for (const unsigned char value : name)
        {
            if (value < 0x20 || value == 0x7f || value == '<' || value == '>' || value == ':' || value == '"' ||
                value == '/' || value == '\\' || value == '|' || value == '?' || value == '*')
            {
                label.push_back('_');
            }
            else
            {
                label.push_back(static_cast<char>(value));
            }
        }
        while (!label.empty() && (label.back() == ' ' || label.back() == '.'))
        {
            label.back() = '_';
        }
        if (label.empty() || label == "." || label == "..")
        {
            label = "database";
        }
        return label;
    }

    /// @brief 执行通用文件备份流程，并由派生类完成实际文件写入
    bool DbPoolBackupBase::Backup(const DbPoolBackupSource& source, const DbPoolBackupConfig& config,
                                  std::string& output, std::string& error)
    {
        output.clear();
        error.clear();

        fs::path sourceFs;
        fs::path directory;
        try
        {
            if (source.type != DbPoolBackupSourceType::File &&
                source.type != DbPoolBackupSourceType::Database)
            {
                error = "备份源类型无效";
                return false;
            }
            sourceFs = fs::u8path(source.identifier);
            if (sourceFs.filename().empty())
            {
                error = "备份源标识不是有效的文件名";
                return false;
            }
            if (config.backupDirectory.empty())
            {
                if (source.type == DbPoolBackupSourceType::File)
                {
                    directory = sourceFs.parent_path();
                }
                if (directory.empty())
                {
                    directory = fs::current_path();
                }
            }
            else
            {
                directory = fs::u8path(config.backupDirectory);
            }
        }
        catch (const std::exception& ex)
        {
            error = std::string("备份路径非法：") + ex.what();
            return false;
        }

        std::error_code directoryError;
        if (!fs::exists(directory, directoryError))
        {
            if (directoryError)
            {
                error = "无法访问备份目录：" + directoryError.message();
                return false;
            }
            if (!fs::create_directories(directory, directoryError) && directoryError)
            {
                error = "创建备份目录失败：" + directoryError.message();
                return false;
            }
        }
        if (!fs::is_directory(directory, directoryError))
        {
            error = directoryError ? "无法访问备份目录：" + directoryError.message() : "备份路径不是目录";
            return false;
        }

        fs::path destinationFs;
        if (!BuildBackupPath(sourceFs, directory, destinationFs, error))
        {
            return false;
        }
        const std::string destinationPath = destinationFs.u8string();

        bool succeeded = false;
        try
        {
            succeeded = BackupToFile(source, destinationPath, error);
        }
        catch (const std::exception& ex)
        {
            error = ex.what();
        }
        catch (...)
        {
            error = "备份过程中发生未知异常";
        }
        if (!succeeded)
        {
            if (error.empty())
            {
                error = "备份失败";
            }
            std::error_code removeError;
            fs::remove(destinationFs, removeError);
            return false;
        }

        RemoveOldBackups(directory, sourceFs, config.maxBackups);
        output = destinationPath;
        return true;
    }
} // namespace Sql
