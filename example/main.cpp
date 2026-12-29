/// @file        example/main.cpp
/// @brief       演示程序：通用连接池 + MySQL 适配组件（初始化 -> 查询 -> 归还 -> 关闭）
/// @author      jyoushitou
/// @date        2026-10-24
/// @copyright   Copyright (c) 2026

#include "DbPool.h"
#include "MySQL_Connection.h"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

/// @brief       演示程序内部实现
namespace
{
    /// @brief      打印用法
    /// @param[in]  exe 可执行文件路径
    void PrintUsage(const char* exe)
    {
        std::printf(
            "用法: %s [ip] [port] [user] [password] [db]\n"
            "示例: %s 127.0.0.1 3306 root 123456 test\n"
            "环境变量: MYSQL_HOST / MYSQL_PORT / MYSQL_USER / MYSQL_PASSWORD / MYSQL_DB\n",
            exe, exe);
    }

    /// @brief      读取环境变量，为空时返回默认值
    /// @param[in]  key      环境变量名
    /// @param[in]  fallback 默认值
    /// @return     环境变量值或默认值
    std::string EnvOr(const char* key, const char* fallback)
    {
        const char* value = std::getenv(key);
        return (value != nullptr && *value != '\0') ? std::string(value) : std::string(fallback);
    }

    /// @brief      字符串转整数
    /// @param[in]  text     待转换文本，可为 nullptr
    /// @param[in]  fallback 文本为空时的默认值
    /// @return     转换结果
    /// @note       非法文本按 0 处理，由 atoi 语义决定
    int ToInt(const char* text, int fallback)
    {
        if (text == nullptr || *text == '\0')
        {
            return fallback;
        }
        return std::atoi(text);
    }

    /// @brief      创建并连接一条 MySQL 连接（供通用连接池的工厂调用）
    /// @param[in]  config      MySQL 连接参数
    /// @param[in]  tempConnect true 临时连接，空闲时可被回收
    /// @return     已连接的 MySQL 连接；失败返回 nullptr
    Sql::Connection* CreateMySQLConnection(const Sql::MySQL::Config& config, bool tempConnect)
    {
        auto* conn = new Sql::MySQL::Connection(tempConnect);
        if (!conn->Connect(config))
        {
            delete conn;
            return nullptr;
        }
        return conn;
    }

    /// @brief      打印一个通用查询结果
    /// @param[in]  result 查询结果
    void PrintResult(const Sql::QueryResult& result)
    {
        if (!result.ok)
        {
            std::printf("查询失败：%s\n", result.error.c_str());
            return;
        }

        for (const Sql::QueryRow& row : result.data.rows)
        {
            for (std::size_t i = 0; i < row.size(); ++i)
            {
                std::printf("%s%s", row[i].has_value() ? row[i]->c_str() : "NULL",
                            (i + 1 < row.size()) ? " | " : "\n");
            }
        }
        std::printf("（共 %zu 行）\n", result.data.rows.size());
        if (!result.info.empty())
        {
            std::printf("附加信息：%s\n", result.info.c_str());
        }
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && (std::strcmp(argv[1], "-h") == 0 || std::strcmp(argv[1], "--help") == 0))
    {
        PrintUsage(argv[0]);
        return 0;
    }

    const std::string ip = (argc > 1) ? argv[1] : EnvOr("MYSQL_HOST", "127.0.0.1");
    const int port = (argc > 2) ? ToInt(argv[2], 3306) : ToInt(EnvOr("MYSQL_PORT", "3306").c_str(), 3306);
    const std::string user = (argc > 3) ? argv[3] : EnvOr("MYSQL_USER", "root");
    const std::string password = (argc > 4) ? argv[4] : EnvOr("MYSQL_PASSWORD", "");
    const std::string db = (argc > 5) ? argv[5] : EnvOr("MYSQL_DB", "mysql");

    std::printf("连接 %s:%d 用户 %s 数据库 %s\n", ip.c_str(), port, user.c_str(), db.c_str());

    Sql::MySQL::Config connectionConfig;
    connectionConfig.host = ip;
    connectionConfig.port = static_cast<unsigned short>(port);
    connectionConfig.user = user;
    connectionConfig.password = password;
    connectionConfig.database = db;
    connectionConfig.connectTimeoutSeconds = 5;

    Sql::DbPoolConfig poolConfig;
    poolConfig.initSize = 2;
    poolConfig.maxSize = 8;
    poolConfig.idleTimeoutSeconds = 60;
    poolConfig.waitQueueMax = 100;

    // 通用连接池通过工厂创建 MySQL 连接
    Sql::DbPool& pool = Sql::DbPool::Instance();
    if (!pool.init(poolConfig,
                   [connectionConfig](bool tempConnect) -> Sql::Connection*
                   { return CreateMySQLConnection(connectionConfig, tempConnect); }))
    {
        std::fprintf(stderr, "连接池初始化失败：请检查地址、账号、密码与数据库名\n");
        return 1;
    }

    std::shared_ptr<Sql::Connection> conn = pool.GetConnection();
    if (conn == nullptr)
    {
        std::fprintf(stderr, "获取连接失败\n");
        pool.shutdown();
        return 1;
    }

    std::printf("\n--- select version(), now() ---\n");
    PrintResult(conn->Query("select version(), now()"));

    // 用完必须归还
    pool.ReConnection(std::move(conn));

    pool.shutdown();
    std::printf("演示结束\n");
    return 0;
}
