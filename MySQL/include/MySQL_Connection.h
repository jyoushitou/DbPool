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
    };

    /// @class       Connection
    /// @brief       单条 MySQL 连接
    /// @details     封装 MySQL C API：建连、断连、Ping、通用 Query 与常用增删改查
    /// @note        由 Sql::DbPool 通过连接工厂创建与保管，业务方通过连接池借出使用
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

        /// @brief      检查连接是否可用
        bool Ping() override;

        // === 通用查询接口（Sql::Connection） ===

        /// @brief      执行无返回结果的语句
        bool QueryNoReturn(const std::string& sql) override;

        // === 查询辅助接口（统一返回通用 QueryResult） ===

        /// @brief      全表查询（原始 SQL 片段，走 MySQL 原生快速路径）
        QueryResult Select(const std::string& columns, const std::string& tables,
                           const QueryPage& page = QueryPage{}) override;
        /// @brief      安全全表查询（列名列表与单个表名）
        QueryResult Select(const std::vector<std::string>& columns, const std::string& table,
                           const QueryPage& page = QueryPage{}) override;
        /// @brief      安全全表查询（逗号分隔列名与单个表名）
        QueryResult SelectSafe(const std::string& columns, const std::string& table,
                               const QueryPage& page = QueryPage{}) override;
        /// @brief      带一个原始条件的查询
        QueryResult SelectWhere(const std::string& columns, const std::string& tables, const std::string& where,
                                const QueryPage& page = QueryPage{}) override;
        /// @brief      带安全条件的查询（条件值由适配组件转义）
        QueryResult SelectWhere(const std::string& columns, const std::string& tables,
                                const std::vector<DbCondition>& conditions,
                                const QueryPage& page = QueryPage{}) override;
        /// @brief      模糊查询（原始 SQL 片段）
        QueryResult SelectLike(const std::string& columns, const std::string& tables, const std::string& where,
                               const std::string& value, const QueryPage& page = QueryPage{}) override;
        /// @brief      带安全 LIKE 条件的查询（条件值由适配组件转义）
        QueryResult SelectLike(const std::string& columns, const std::string& tables,
                               const DbCondition& condition, const QueryPage& page = QueryPage{}) override;

        // === DML / DDL 接口（走 MySQL 原生快速路径） ===

        /// @brief      插入一行数据
        DbResult Insert(const std::string& table, const std::vector<DbFieldValue>& fields) override;
        /// @brief      更新满足条件的数据
        DbResult Update(const std::string& table, const std::vector<DbFieldValue>& fields,
                        const std::vector<DbCondition>& conditions) override;
        /// @brief      删除表内全部数据
        DbResult Delete(const std::string& table) override;
        /// @brief      按条件删除数据
        DbResult DeleteWhere(const std::string& table, const std::vector<DbCondition>& conditions) override;
        /// @brief      创建表
        DbResult Create(const std::string& table, const std::string& definition) override;
        /// @brief      修改表结构
        DbResult Alter(const std::string& table, const std::string& action) override;
        /// @brief      删除表
        DbResult Drop(const std::string& table) override;
        /// @brief      执行 DDL 语句
        DbResult ExecuteDDL(const std::string& sql) override;

        // === 其他 ===
        /// @brief      日志归档（未实现）
        bool InsertLog();

    protected:
        /// @brief 将值转义为 SQL 字面量（nullopt 输出 NULL）
        bool QuoteValue(const DbValue& value, std::string& out) const override;

        /// @brief 执行后端原始查询（由基类 Query() 统一做开关检查）
        QueryResult QueryImpl(const std::string& sql) override;

        /// @brief 查询当前数据库中的所有表名
        bool QueryTableNames(std::vector<std::string>& names) override;

    private:
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        /// @brief      断开连接
        bool DisConnect();

        /// @brief      使用 MySQL 原生接口执行查询
        /// @param[in]  sql               完整 SQL
        /// @param[in]  allowNoResultSet  true 时无结果集视为成功，false 时视为失败
        /// @return     通用查询结果
        QueryResult ExecuteQuery(const std::string& sql, bool allowNoResultSet);

        /// @brief      执行不返回结果集的 SQL，返回数据库状态
        /// @param[in]  sql 完整 SQL
        /// @return     Success / Failed / NotConnected
        DbResult ExecuteNoResult(const std::string& sql);

        /// @brief      向 SQL 追加转义后的字段值
        /// @param[in]  value 字段值；nullopt 输出 NULL
        /// @param[in,out] sql 正在构造的 SQL
        /// @return     true 追加成功；false 未连接或值包含 NUL
        bool AppendValueLiteral(const DbValue& value, std::string& sql) const;

        /// @brief      向 SQL 追加 WHERE 条件（多个条件按 AND 组合）
        /// @param[in]  conditions 非空条件列表
        /// @param[in,out] sql 正在构造的 SQL
        /// @return     Success / Failed / InvalidParam
        DbResult AppendConditionsSql(const std::vector<DbCondition>& conditions, std::string& sql) const;

        /// @brief      将 MySQL 原生结果集转换为通用 QueryResult（并释放结果集）
        QueryResult ConvertResult(MYSQL_RES* res);

        MYSQL* conn = nullptr;    ///< 底层 MySQL 句柄
    };
} // namespace Sql::MySQL

namespace Sql
{
    using MySQLConfig = MySQL::Config;
} // namespace Sql
