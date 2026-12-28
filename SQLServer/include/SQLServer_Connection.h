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
#include <vector>

#include <sql.h>
#include <sqlext.h>

#include "Utils.h"
#include "Connection.h"
#include "DbPoolConfig.h"

namespace Sql::SQLServer
{
    /// @brief SQL Server（ODBC）连接参数
    /// @details 继承公共的 host/port/user/password/database/connectTimeoutSeconds：
    ///          host 可以是主机名、实例名、tcp:host 或 lpc:host；port=0 表示不追加 ",port"；
    ///          user/password 仅在 trustedConnection=false 时使用；connectTimeoutSeconds 作为登录超时。
    ///          connectionString 非空时直接使用完整连接字符串，忽略零散字段。
    struct Config : Sql::ConnectionConfig
    {
        /// @brief 设置 SQL Server 默认端口 1433
        Config()
        {
            port = 1433;
        }

        /// @brief 完整 ODBC 连接字符串；非空时直接使用，忽略零散字段
        std::string connectionString;
        /// @brief ODBC 驱动名称（Driver=）
        std::string driver = "ODBC Driver 18 for SQL Server";
        /// @brief true 使用 Windows 集成认证（Trusted_Connection=yes）
        bool trustedConnection = false;
        /// @brief 是否要求加密（Driver 18 默认会加密，本地调试通常设为 false）
        bool encrypt = false;
        /// @brief Encrypt=yes 时是否信任服务器证书
        bool trustServerCertificate = true;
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

        /// @brief      关闭 ODBC 连接并释放句柄（可重复调用）
        void DisConnect();

    protected:
        /// @brief 将值转义为 SQL 字面量（nullopt 输出 NULL）
        bool QuoteValue(const DbValue& value, std::string& out) const override;

        /// @brief 执行后端原始查询（由基类 Query() 统一做开关检查）
        QueryResult QueryImpl(const std::string& sql) override;

        /// @brief 查询当前数据库中的所有表名
        bool QueryTableNames(std::vector<std::string>& names) override;

        /// @brief 生成 SQL Server 分页 SQL 片段
        std::string PaginationClause(std::size_t offset, std::size_t limit) const override;

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        SQLHENV env = SQL_NULL_HENV;   ///< ODBC 环境句柄
        SQLHDBC dbc = SQL_NULL_HDBC;   ///< ODBC 连接句柄
    };
} // namespace Sql::SQLServer
