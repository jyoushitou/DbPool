/// @file        backup_unavailable_smoke.cpp
/// @brief       仅链接 DbPool 核心：未注册备份组件时启动备份抛异常，自定义组件可注册、替换与清除
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "DbPool.h"

#include <any>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>

namespace
{
    class StubBackupComponent final : public Sql::DbPoolBackupBase
    {
    public:
        StubBackupComponent() : Sql::DbPoolBackupBase("stub")
        {
        }

        bool ResolveSource(const std::any&, Sql::DbPoolBackupSource& source, std::string&) override
        {
            source = Sql::DbPoolBackupSource{};
            source.type = Sql::DbPoolBackupSourceType::File;
            source.identifier = "stub-source";
            return true;
        }

    protected:
        bool BackupToFile(const Sql::DbPoolBackupSource&, const std::string& destination,
                          std::string&) override
        {
            std::ofstream file(destination, std::ios::binary);
            file << "stub-output";
            return file.good();
        }
    };

    bool StartBackupThrows(Sql::DbPool& pool)
    {
        try
        {
            (void)pool.StartBackup(Sql::DbPoolBackupConfig{});
            return false;
        }
        catch (const std::runtime_error&)
        {
            return true;
        }
        catch (...)
        {
            return false;
        }
    }
} // namespace

int main()
{
    Sql::DbPool& pool = Sql::DbPool::Instance();
    if (!StartBackupThrows(pool))
    {
        std::printf("dbpool backup unavailable test FAILED: StartBackup() did not throw without a component\n");
        return 1;
    }

    pool.SetBackupComponent(std::make_shared<StubBackupComponent>());
    if (pool.StartBackup(Sql::DbPoolBackupConfig{}) != Sql::DbPoolResult::NotInitialized)
    {
        std::printf("dbpool backup unavailable test FAILED: custom backup component was not accepted\n");
        return 1;
    }

    pool.SetBackupComponent(nullptr);
    if (!StartBackupThrows(pool))
    {
        std::printf("dbpool backup unavailable test FAILED: clearing the component did not restore the exception\n");
        return 1;
    }

    if (pool.IsBackupRunning() || pool.StopBackup() != Sql::DbPoolResult::Success)
    {
        std::printf("dbpool backup unavailable test FAILED: backup state is unexpected\n");
        return 1;
    }

    std::printf("dbpool backup unavailable test passed\n");
    return 0;
}
