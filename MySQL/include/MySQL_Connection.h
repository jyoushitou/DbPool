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
#include <vector>

#include <mysql.h>

// 统一日志 / IO 组件（vcpkg 包 jyoushitou-utils，导入目标 jyoushitou::Utils）
#include "Utils.h"
#include "Connection.h"
#include "DbPoolConfig.h"

namespace Sql::MySQL
{
    /// @brief MySQL 连接参数
    /// @details 继承公共的地址、端口、账号、密码、数据库名和建连超时，只覆盖 MySQL 默认值
    struct Config : Sql::ConnectionConfig
    {
        /// @brief 设置 MySQL 默认端口 3306 与默认账号 root
        Config()
        {
            port = 3306;
            user = "root";
        }

        std::string mysqldumpPath = "mysqldump"; ///< 备份使用的 mysqldump 可执行文件或 PATH 中的命令名
    };

    /// @class       Connection
    /// @brief       单条 MySQL 连接
    /// @details     封装 MySQL C API：建连、断连、Ping、通用 Query 与常用增删改查
        /// @note        由 Sql::DbPool 按连接类型模板创建与保管，业务方通过连接池借出使用
    /// @warning     非线程安全，同一条连接同一时刻只能由一个线程使用
    class Connection : public Sql::Connection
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
        bool Connect(const Config& config);

        /// @brief      向 DbPool 注册 MySQL 备份组件
        /// @note       MySQL 适配组件加载时自动调用，DbPool::init<Connection>() 也会确保注册；
        ///             业务层通常无需直接调用
        static void RegisterBackupComponent();

        /// @brief      检查连接是否可用
        bool Ping() override;

        /// @brief      关闭当前连接并释放底层句柄（可重复调用）
        void Close() noexcept override;

        // === 基类接口的 MySQL 原生实现 ===
        // 查询辅助接口与 DML/DDL 的校验、拼装逻辑复用 Sql::Connection，
        // 底层分别由 QueryImpl() 与 QueryNoReturnImpl() 执行。

        // === MySQL 专属 DDL 扩展 ===

        /// @brief      保留基类的 Create(table, definition)
        using Sql::Connection::Create;

        /// @brief      创建表并追加 MySQL 表级选项
        /// @param[in]  table        表名
        /// @param[in]  definition   列定义与约束，如 "id BIGINT PRIMARY KEY, name VARCHAR(64)"
        /// @param[in]  tableOptions 表级选项，如 "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"；可为空
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    definition 与 tableOptions 会原样拼接到 SQL，必须来自可信代码
        /// @note       definition 与 tableOptions 会做 DDL 片段安全检查；片段无需以分号结尾
        DbResult Create(const std::string& table, const std::string& definition,
                        const std::string& tableOptions);

        /// @brief      使用 SELECT 结果创建表（CREATE TABLE ... AS SELECT）
        /// @param[in]  table        新表名
        /// @param[in]  selectSql    查询 SQL 片段，如 "SELECT * FROM users"
        /// @param[in]  tableOptions 表级选项，如 "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"；可为空
        /// @return     Success / Failed / Disabled / NotConnected / InvalidParam
        /// @warning    selectSql 与 tableOptions 会原样拼接到 SQL，必须来自可信代码
        /// @note       selectSql 须为单条 SELECT/WITH 查询，tableOptions 会做 DDL 片段安全检查；
        ///             片段无需以分号结尾
        DbResult CreateAs(const std::string& table, const std::string& selectSql,
                          const std::string& tableOptions = std::string());

        // === 其他 ===
        /// @brief      日志归档（未实现）
        bool InsertLog();

    protected:
        /// @brief 将值转义为 SQL 字面量（nullopt 输出 NULL）
        bool QuoteValue(const DbValue& value, std::string& out) const override;

        /// @brief 执行后端原始查询（由基类 Query() 统一做开关检查）
        QueryResult QueryImpl(const std::string& sql) override;

        /// @brief 执行无返回结果的原始 SQL（由基类 QueryNoReturn() 统一上报所属连接池）
        bool QueryNoReturnImpl(const std::string& sql) override;

        /// @brief 查询当前数据库中的所有表名
        bool QueryTableNames(std::vector<std::string>& names) override;

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        /// @brief      断开连接
        bool DisConnect();

        /// @brief      将 MySQL 原生结果集转换为通用 QueryResult（并释放结果集）
        QueryResult ConvertResult(MYSQL_RES* res);

        MYSQL* conn = nullptr;    ///< 底层 MySQL 句柄
    };
} // namespace Sql::MySQL

namespace Sql
{
    using MySQLConfig = MySQL::Config;
} // namespace Sql
