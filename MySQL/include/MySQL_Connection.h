/// @file        MySQL/include/MySQL_Connection.h
/// @brief       MySQL 后端：建连、Ping、增删改查封装
/// @author      jyoushitou
/// @date        2026-10-24
/// @copyright   Copyright (c) 2026

// 防止重复包含
#pragma once

#ifdef _WIN32
// mysql.h 与 windows.h 都要用 socket 相关定义，统一走 winsock2
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#endif

#include <string>

#include <mysql.h>

// 统一日志 / IO 组件（vcpkg 包 jyoushitou-utils，导入目标 jyoushitou::Utils）
#include "Utils.h"
#include "IConnection.h"
#include "QueryResult.h"

namespace Sql::MySQL
{
    /// @brief MySQL 连接参数
    struct Config
    {
        std::string host = "127.0.0.1";                ///< 服务器地址
        unsigned short port = 3306;                    ///< 服务器端口
        std::string user = "root";                     ///< 用户名
        std::string password;                          ///< 密码
        std::string database;                          ///< 数据库名
        unsigned int connectTimeoutSeconds = 5;        ///< 建连超时（秒）
    };

    /// @class       Connection
    /// @brief       单条 MySQL 连接
    /// @details     封装 MySQL C API：建连、断连、Ping、通用 Query 与常用增删改查
    /// @note        由 Sql::DbPool 通过连接工厂创建与保管，业务方通过连接池借出使用
    /// @warning     非线程安全，同一条连接同一时刻只能由一个线程使用
    class Connection : public IConnection
    {
    public:
        /// @brief      构造函数
        /// @param[in]  TempConnect true 临时连接（空闲可被回收）；false 常驻连接
        /// @note       构造不发起网络连接，需再调用 Connect()
        explicit Connection(bool TempConnect);

        /// @brief      析构函数
        ~Connection() override;

        /// @brief      连接 MySQL
        /// @return     true 连接成功；false 失败（内部已关闭句柄）
        bool Connect(const std::string ip, const unsigned int port, const std::string user, const std::string password,
                     const std::string db, const unsigned int TimeOut);

        /// @brief      使用 Config 连接 MySQL
        bool Connect(const Config& config)
        {
            return Connect(config.host, config.port, config.user, config.password, config.database,
                           config.connectTimeoutSeconds);
        }

        /// @brief      检查连接是否可用
        bool Ping() override;

        /// @brief      获取原始句柄
        /// @return     MYSQL* 句柄，未连接时为 nullptr
        /// @warning    调用方不得自行 mysql_close()，所有权仍属于本对象
        MYSQL* GetConn();

        // === 通用查询接口（IConnection） ===

        /// @brief      执行无返回结果的语句
        bool QueryNoReturn(const std::string& sql) override;

        /// @brief      执行 SQL 并把结果集转换为通用 QueryResult
        QueryResult Query(const std::string& sql) override;

        // === 查询（MySQL 原生结果集） ===

        MYSQL_RES* Select(const std::string& row, const std::string& tables);
        MYSQL_RES* SelectWhere(const std::string& row, const std::string& tables, const std::string& where);
        MYSQL_RES* SelectLike(const std::string& row, const std::string& tables, const std::string& where,
                              const std::string& value);

        // === 插入 ===

        bool Insert(const std::string& tables, const std::string& list, const std::string& value);

        /// @brief      日志归档（未实现）
        bool InsertLog();

        // === 更新 ===

        bool Update(const std::string& table, const std::string& list, const std::string& where);

        // === 删除 ===

        bool Delete(const std::string& table);
        bool DeleteWhere(const std::string& tables, const std::string& where);

        // === 自定义语句 ===

        /// @brief      执行有返回结果的语句
        /// @return     结果集；未连接、执行失败或无结果时返回 nullptr
        /// @warning    结果集需调用方 mysql_free_result() 释放
        MYSQL_RES* QueryReturn(const std::string sql);

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        /// @brief      断开连接
        bool DisConnect();

        MYSQL* conn = nullptr;    ///< 底层 MySQL 句柄
        bool Connecting = false;  ///< 是否已连接
    };
} // namespace Sql::MySQL

namespace Sql
{
    using MySQLConfig = MySQL::Config;
    using Connection = MySQL::Connection; ///< 兼容旧名字
} // namespace Sql
