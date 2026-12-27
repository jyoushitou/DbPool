/// @file        SQLServer/include/SQLServer_Connection.h
/// @brief       SQL Server 后端：基于 ODBC C API 的单连接封装
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#ifdef _WIN32
// sqltypes.h / windows.h 与 winsock2 的顺序要和 MySQL 头文件共存
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#endif

#include <string>

#include <sql.h>
#include <sqlext.h>

#include "Utils.h"
#include "Connection.h"
#include "QueryResult.h"

namespace Sql::SQLServer
{
    /// @brief SQL Server（ODBC）连接参数
    struct Config
    {
        /// @brief 完整 ODBC 连接字符串；非空时直接使用，忽略下面的零散字段
        std::string connectionString;
        /// @brief ODBC 驱动名称（Driver=）
        std::string driver = "ODBC Driver 18 for SQL Server";
        /// @brief 服务器地址；可以是主机名、实例名、tcp:host 或 lpc:host（共享内存）
        std::string server = "127.0.0.1";
        /// @brief 端口；0 表示不追加 ",port"（例如使用 lpc: 共享内存时）
        unsigned short port = 1433;
        /// @brief 数据库名
        std::string database;
        /// @brief 登录用户名（trustedConnection=false 时使用）
        std::string user;
        /// @brief 登录密码（trustedConnection=false 时使用）
        std::string password;
        /// @brief true 使用 Windows 集成认证（Trusted_Connection=yes）
        bool trustedConnection = false;
        /// @brief 是否要求加密（Driver 18 默认会加密，本地调试通常设为 false）
        bool encrypt = false;
        /// @brief Encrypt=yes 时是否信任服务器证书
        bool trustServerCertificate = true;
        /// @brief 登录超时时间（秒）
        unsigned int loginTimeoutSeconds = 5;
    };

    /// @class       Connection
    /// @brief       单条 SQL Server（ODBC）连接
    /// @warning     非线程安全，同一条连接同一时刻只能由一个线程使用
    class Connection final : public Sql::Connection
    {
    public:
        explicit Connection(bool TempConnect);
        ~Connection() override;

        /// @brief      使用 ODBC C API 建立 SQL Server 连接
        /// @return     true 成功；false 失败（内部已释放 ODBC 句柄并记录诊断信息）
        bool Connect(const Config& config);

        /// @brief      检查连接是否可用（执行 SELECT 1）
        bool Ping() override;

        /// @brief      执行不返回结果集的 SQL
        bool QueryNoReturn(const std::string& sql) override;

        /// @brief      执行 SQL 并返回通用结果集
        QueryResult Query(const std::string& sql) override;

        /// @brief      获取原始 ODBC 连接句柄
        /// @warning    调用方不得自行 SQLDisconnect / SQLFreeHandle，所有权仍属于本对象
        SQLHDBC GetConn() const noexcept;

        /// @brief      是否已连接到 SQL Server
        bool IsConnected() const noexcept;

        /// @brief      关闭 ODBC 连接并释放句柄（可重复调用）
        void DisConnect();

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        SQLHENV env = SQL_NULL_HENV;   ///< ODBC 环境句柄
        SQLHDBC dbc = SQL_NULL_HDBC;   ///< ODBC 连接句柄
        bool connecting = false;       ///< 是否已连接
    };
} // namespace Sql::SQLServer
