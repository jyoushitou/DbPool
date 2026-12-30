/// @file        Common/include/Connection.h
/// @brief       通用数据库连接基类
/// @author      jyoushitou
/// @date        2026-12-27
/// @copyright   Copyright (c) 2026

#pragma once

#include <cstddef>
#include <ctime>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "Common.h"
#include "QueryResult.h"
#include "QueryTable.h"

namespace Sql
{
    class DbPool;

    /// @class       Connection
    /// @brief       通用单连接基类（单连接对象的基类）
    /// @details     保存连接池需要的公共元数据（临时连接标记、最后使用时间），并约定
    ///              各数据库适配组件都必须实现的 Ping / 执行 / 查询接口，并提供基于 QueryNoReturn 的
    ///              通用 Insert / Update / Delete / DeleteWhere 与 ExecuteDDL 辅助接口。
    ///              由 DbPool 创建并借出的连接会把 Query 和各 Select* 辅助接口成功执行的 SELECT 结果写入
    ///              所属连接池的查询结果缓存；成功执行其他语句时清空缓存，其中写入会计入所属连接池的
    ///              表修改频率（DML 辅助接口使用已知表名，原始 SQL 使用解析出的目标表名）。独立连接不参与缓存。
    /// @warning     非线程安全，同一条连接同一时刻只能由一个线程使用
    class Connection : public std::enable_shared_from_this<Connection>
    {
        friend class DbPool;

    public:
        /// @brief      构造函数
        /// @param[in]  tempConnect true 临时连接（可被监控线程空闲回收）；false 常驻连接
        explicit Connection(bool tempConnect);

        virtual ~Connection() = default;

        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        /// @brief      关闭当前连接并释放底层数据库句柄（可重复调用）
        /// @details    仅使连接失效，不销毁 Connection 对象本身；连接池销毁时会调用此接口关闭仍被借出的连接
        /// @note       关闭后连接进入未连接状态，调用方应停止使用；对象内存在最后一个 shared_ptr 释放时回收
        virtual void Close() noexcept = 0;

        /// @brief      将当前连接向下转换为指定子类的 shared_ptr
        /// @tparam     T 目标连接子类
        /// @return     转换成功时返回与当前对象共享所有权的 shared_ptr；类型不匹配或对象未由 shared_ptr
        ///             管理时返回空指针
        /// @warning    返回的 shared_ptr 会延长连接对象生命周期，但不会自动归还连接池；
        ///             调用方仍须按连接池约定调用 ReConnection()，归还后不得继续通过该指针访问连接
        /// @note       通过 dynamic_cast 进行运行时类型检查，并与当前持有连接的 shared_ptr 共享所有权控制块
        template <typename T>
        std::shared_ptr<T> AsShared()
        {
            static_assert(std::is_base_of<Connection, T>::value, "T must derive from Sql::Connection");
            std::shared_ptr<Connection> self = weak_from_this().lock();
            if (!self)
            {
                return nullptr;
            }
            T* derived = dynamic_cast<T*>(self.get());
            if (derived == nullptr)
            {
                return nullptr;
            }
            return std::shared_ptr<T>(self, derived);
        }

        /// @brief      检查连接是否仍可用
        /// @return     true 正常；false 已断开或检测失败
        /// @note       失败时后端应把自身状态置为未连接
        virtual bool Ping() = 0;

        /// @brief      执行不返回结果集的 SQL
        /// @param[in]  sql 完整 SQL
        /// @return     true 执行成功；false 未连接或执行失败
        /// @note       连接由 DbPool 借出时，执行成功会清空所属连接池的缓存并保留已有修改频率统计；
        ///             原始写入 SQL 能识别出目标表时也会计入表修改频率。独立创建的 Connection 不参与连接池缓存。
        ///             后端通过 QueryNoReturnImpl() 实现原始执行
        bool QueryNoReturn(const std::string& sql);

        /// @brief      执行 SQL 并返回通用结果
        /// @param[in]  sql 完整 SQL
        /// @return     通用查询结果；失败时 ok 为 false、status 为具体状态且 error 有原因
        /// @note       连接由 DbPool 借出且执行成功时，SELECT 结果会写入所属连接池的查询结果缓存，
        ///             其他成功语句会清空所属连接池的缓存，其中写入会在识别到目标表时计入表修改频率；
        ///             独立创建的 Connection 不参与连接池缓存
        QueryResult Query(const std::string& sql);

        /// @brief      全表查询（原始 SQL 片段）
        /// @param[in]  columns 列名或 SQL 表达式，如 "id,name"
        /// @param[in]  tables  表名或 JOIN 表达式
        /// @param[in]  page    分页参数；强制分页开启时 pageSize 必须大于 0
        /// @return     通用查询结果
        /// @warning    columns 与 tables 会直接拼接到 SQL，外部输入需先自行校验
        /// @note       受 SetRawQueryEnabled 开关控制
        virtual QueryResult Select(const std::string& columns, const std::string& tables,
                                   const QueryPage& page = QueryPage{});

        /// @brief      安全全表查询（只允许简单列名和单个简单表名）
        /// @param[in]  columns 列名列表，如 {"id", "name"}；仅允许单个 "*" 表示全部列
        /// @param[in]  table   单个表名
        /// @param[in]  page    分页参数；强制分页开启时 pageSize 必须大于 0
        /// @return     通用查询结果
        /// @note       不受 SetRawQueryEnabled 开关限制
        virtual QueryResult Select(const std::vector<std::string>& columns, const std::string& table,
                                   const QueryPage& page = QueryPage{});

        /// @brief      安全全表查询（逗号分隔的简单列名和单个简单表名）
        /// @param[in]  columns 列名列表，如 "id,name"；支持 "*"
        /// @param[in]  table   单个表名
        /// @param[in]  page    分页参数；强制分页开启时 pageSize 必须大于 0
        /// @return     通用查询结果
        /// @note       不受 SetRawQueryEnabled 开关限制
        virtual QueryResult SelectSafe(const std::string& columns, const std::string& table,
                                       const QueryPage& page = QueryPage{});

        /// @brief      带原始条件的查询
        /// @param[in]  columns 列名或 SQL 表达式
        /// @param[in]  tables  表名或 JOIN 表达式
        /// @param[in]  where   条件表达式，如 "id=1"
        /// @param[in]  page    分页参数；强制分页开启时 pageSize 必须大于 0
        /// @return     通用查询结果
        /// @warning    where 是 SQL 片段，外部输入需先自行校验
        /// @note       受 SetRawQueryEnabled 开关控制
        virtual QueryResult SelectWhere(const std::string& columns, const std::string& tables, const std::string& where,
                                        const QueryPage& page = QueryPage{});

        /// @brief      带安全条件的查询（条件值由适配组件转义）
        /// @param[in]  columns    列名，支持 "*"
        /// @param[in]  tables     表名
        /// @param[in]  conditions 非空条件列表，多个条件按 AND 组合
        /// @param[in]  page       分页参数；强制分页开启时 pageSize 必须大于 0
        /// @return     通用查询结果
        /// @note       不受 SetRawQueryEnabled 开关限制
        virtual QueryResult SelectWhere(const std::string& columns, const std::string& tables,
                                        const std::vector<DbCondition>& conditions,
                                        const QueryPage& page = QueryPage{});

        /// @brief      模糊查询
        /// @param[in]  columns 列名或 SQL 表达式
        /// @param[in]  tables  表名
        /// @param[in]  where   条件列
        /// @param[in]  value   匹配值 SQL 字面量，如 "'%abc%'"
        /// @param[in]  page    分页参数；强制分页开启时 pageSize 必须大于 0
        /// @return     通用查询结果
        /// @warning    where 与 value 不做转义，外部输入请先自行转义
        /// @note       受 SetRawQueryEnabled 开关控制
        virtual QueryResult SelectLike(const std::string& columns, const std::string& tables, const std::string& where,
                                       const std::string& value, const QueryPage& page = QueryPage{});

        /// @brief      带安全 LIKE 条件的查询（条件值由适配组件转义）
        /// @param[in]  columns   列名，支持 "*"
        /// @param[in]  tables    表名
        /// @param[in]  condition LIKE 条件；op 必须为 DbCompareOp::Like
        /// @param[in]  page      分页参数；强制分页开启时 pageSize 必须大于 0
        /// @return     通用查询结果
        /// @note       不受 SetRawQueryEnabled 开关限制
        virtual QueryResult SelectLike(const std::string& columns, const std::string& tables,
                                       const DbCondition& condition, const QueryPage& page = QueryPage{});

        /// @brief      获取当前数据库下所有表的结构
        /// @return     表名到表结构的只读映射；未连接时为空
        const QueryTableMap& GetTableStructures() const noexcept;

        /// @brief      使用上层提供的表结构缓存替换当前缓存
        /// @param[in]  structures 表名到表结构的映射；key 会同步写入对应 QueryTable::name
        /// @note       可由上层连接池在连接成功后传入，以复用已有表结构元数据
        void SetTableStructures(QueryTableMap structures);

        /// @brief      重新加载当前数据库下所有表的结构
        /// @return     true 全部加载成功；false 未连接或部分表结构加载失败
        bool RefreshTableStructures();

        /// @brief      设置是否允许直接使用 Query(sql) 执行裸 SQL
        /// @param[in]  enabled true 允许；false 禁止
        void SetRawQueryEnabled(bool enabled) noexcept;

        /// @brief      是否允许直接使用 Query(sql) 执行裸 SQL
        bool IsRawQueryEnabled() const noexcept;

        /// @brief      设置是否强制 Select 查询辅助接口携带分页参数
        /// @param[in]  enabled true 强制分页；false 不强制
        void SetForcePaginationEnabled(bool enabled) noexcept;

        /// @brief      是否强制分页
        bool IsForcePaginationEnabled() const noexcept;

        /// @brief      插入一行数据
        /// @param[in]  table  表名；只允许简单标识符（可带点号分隔的 schema）
        /// @param[in]  fields 列名与列值列表
        /// @return     Success / Failed / NotConnected / InvalidParam
        /// @warning    表名和列名会做标识符校验，值由适配组件转义为 SQL 字面量
        /// @note       表结构可用时，字段列必须存在且值须符合列类型与约束；结构无法获取时跳过该表结构校验
        virtual DbResult Insert(const std::string& table, const std::vector<DbFieldValue>& fields);

        /// @brief      更新满足条件的数据
        /// @param[in]  table      表名
        /// @param[in]  fields     列名与新值列表
        /// @param[in]  conditions 非空条件列表，多个条件按 AND 组合
        /// @return     Success / Failed / NotConnected / InvalidParam
        /// @warning    表名和列名会做标识符校验，值由适配组件转义为 SQL 字面量
        /// @note       表结构可用时，字段列与条件列必须存在，字段值和非 NULL 条件值须符合列类型与约束；
        ///             条件值为 NULL 时允许用于 IS NULL / IS NOT NULL；结构无法获取时跳过表结构校验
        virtual DbResult Update(const std::string& table, const std::vector<DbFieldValue>& fields,
                                const std::vector<DbCondition>& conditions);

        /// @brief      删除表内全部数据
        /// @param[in]  table 表名；只允许简单标识符（可带点号分隔的 schema）
        /// @return     Success / Failed / NotConnected / InvalidParam
        /// @warning    删除全表数据且不可恢复
        virtual DbResult Delete(const std::string& table);

        /// @brief      按条件删除数据
        /// @param[in]  table      表名
        /// @param[in]  conditions 非空条件列表，多个条件按 AND 组合
        /// @return     Success / Failed / NotConnected / InvalidParam
        /// @warning    表名和列名会做标识符校验，值由适配组件转义为 SQL 字面量
        /// @note       表结构可用时，条件列必须存在且非 NULL 条件值须符合列类型与约束；
        ///             条件值为 NULL 时允许用于 IS NULL / IS NOT NULL；结构无法获取时跳过表结构校验
        virtual DbResult DeleteWhere(const std::string& table, const std::vector<DbCondition>& conditions);

        /// @brief      创建表
        /// @param[in]  table      表名
        /// @param[in]  definition 列定义与约束，如 "id INTEGER PRIMARY KEY, name TEXT"
        /// @return     操作结果（Success / Failed / Disabled / NotConnected / InvalidParam）
        /// @warning    definition 是 DDL SQL 片段，必须来自可信代码
        /// @note       definition 会做 DDL 片段安全检查，禁止分号、`--` / `/* */` 注释和未闭合的引号/括号
        virtual DbResult Create(const std::string& table, const std::string& definition);

        /// @brief      修改表结构
        /// @param[in]  table  表名
        /// @param[in]  action 修改动作，如 "ADD COLUMN age INTEGER"
        /// @return     操作结果（Success / Failed / Disabled / NotConnected / InvalidParam）
        /// @warning    action 是 DDL SQL 片段，必须来自可信代码
        /// @note       action 会做 DDL 片段安全检查，禁止分号、`--` / `/* */` 注释和未闭合的引号/括号
        virtual DbResult Alter(const std::string& table, const std::string& action);

        /// @brief      删除表
        /// @param[in]  table 表名
        /// @return     操作结果（Success / Failed / Disabled / NotConnected）
        /// @warning    删除表及其中全部数据且不可恢复；SQL 片段直接拼接
        virtual DbResult Drop(const std::string& table);

        /// @brief      执行 DDL 语句（CREATE / ALTER / DROP / TRUNCATE 等）
        /// @param[in]  sql 完整 DDL SQL
        /// @return     操作结果（Success / Failed / Disabled / NotConnected / InvalidParam）
        /// @note       仅允许单条语句，可带一个结尾分号；禁止 `--` / `/* */` 注释。仅在 DDL 已启用时执行；
        ///             QueryNoReturn 不受这些限制
        virtual DbResult ExecuteDDL(const std::string& sql);

        /// @brief      设置是否允许执行 DDL 接口
        /// @param[in]  enabled true 允许；false 禁止
        void SetDDLEnabled(bool enabled) noexcept;

        /// @brief      DDL 接口当前是否可用
        bool IsDDLEnabled() const noexcept;

        /// @brief      检查 DDL 片段是否安全
        /// @param[in]  fragment  待检查的 SQL 片段（如列定义、表选项、ALTER 动作）
        /// @param[in]  allowEmpty 是否允许空片段
        /// @return     true 通过；false 包含 NUL、分号、`--` / `/* */` 注释，或引号/括号未闭合
        /// @note       引号包裹的字符串和标识符中的分号/注释字符不参与判断
        static bool ValidateDDLFragment(const std::string& fragment, bool allowEmpty = false);

        /// @brief      检查 CTAS 的 SELECT 片段是否安全
        /// @param[in]  sql 查询 SQL，须以 SELECT 或 WITH 开头
        /// @return     true 通过；false 不是单条 SELECT/WITH 查询或包含危险片段
        static bool ValidateSelectSql(const std::string& sql);

        /// @brief      检查完整 DDL 语句是否安全
        /// @param[in]  sql 完整 SQL，可带一个结尾分号
        /// @return     true 通过；false 包含多条语句、`--` / `/* */` 注释或未闭合的引号/括号
        static bool ValidateDDLStatement(const std::string& sql);

        /// @brief      获取连接类型
        /// @return     true 临时连接；false 常驻连接
        bool GetTempConnect() const noexcept;

        /// @brief      是否已连接到数据库
        bool IsConnected() const noexcept;

        /// @brief      获取连接的空闲时间（距最后一次使用或归还的秒数）
        /// @return     空闲秒数
        long long GetIdleSeconds() const noexcept;

    protected:
        /// @brief 刷新最后使用时间
        /// @details 供后端子类在成功操作后调用，连接池归还空闲连接时也会刷新空闲计时
        void SetUpdateLastTime() noexcept;

        /// @brief 校验简单标识符（字母/数字/下划线，可带点号分隔的 schema）
        static bool ValidateIdentifier(const std::string& name);

        /// @brief 校验逗号分隔的标识符列表；allowStar 为 true 时允许单个 "*"
        static bool ValidateIdentifierList(const std::string& list, bool allowStar = false);

        /// @brief 校验并构造 WHERE 条件 SQL（多个条件按 AND 组合）
        DbResult BuildConditionsSql(const std::vector<DbCondition>& conditions, std::string& out) const;

        /// @brief 检查裸 SQL 查询开关；禁用时填充失败结果
        /// @param[out] result    禁用时写入的错误结果，status 为 QueryStatus::Disabled
        /// @param[in]  operation 操作名称，用于错误信息
        /// @return     true 允许执行；false 已被禁用
        bool CheckRawQueryEnabled(QueryResult& result, const char* operation) const;

        /// @brief 校验分页参数与强制分页开关，并生成分页 SQL 片段
        /// @param[in]  page   分页参数
        /// @param[out] clause 分页 SQL 片段；不需要分页时为空
        /// @param[out] result 校验失败时的错误结果，status 为 QueryStatus::InvalidParam
        /// @return     true 允许执行；false 校验失败
        bool BuildPaginationSql(const QueryPage& page, std::string& clause, QueryResult& result) const;

        /// @brief 校验并生成带条件的 SELECT SQL
        /// @param[in]  columns    列名，支持 "*"
        /// @param[in]  tables     表名
        /// @param[in]  conditions 条件列表
        /// @param[in]  page       分页参数
        /// @param[out] result     校验失败时的错误结果
        /// @return     成功时返回完整 SQL；校验失败时返回空字符串
        std::string BuildSelectWhereSql(const std::string& columns, const std::string& tables,
                                        const std::vector<DbCondition>& conditions, const QueryPage& page,
                                        QueryResult& result) const;

        /// @brief 生成后端分页 SQL 片段（默认 LIMIT/OFFSET）
        /// @param[in]  offset 跳过的行数
        /// @param[in]  limit  返回的最大行数
        virtual std::string PaginationClause(std::size_t offset, std::size_t limit) const;

        /// @brief 校验一个值是否符合列数据类型与列约束
        /// @param[in]  value      待校验值；nullopt 表示 NULL
        /// @param[in]  type       列数据类型
        /// @param[in]  constraint 列约束
        /// @param[out] error      可选的失败原因
        /// @return     true 校验通过；false 不合法
        virtual bool ValidateValue(const DbValue& value, DbType type, const QueryColumnConstraint& constraint,
                                   std::string* error = nullptr) const;

        /// @brief 查找表结构；缓存缺失或为空时按需查询当前连接并写入缓存
        /// @param[in]  table 表名
        /// @return     表结构指针；无法获取时返回 nullptr
        const QueryTable* FindTableStructure(const std::string& table);

        /// @brief 按表结构校验待写入字段的列名和值
        /// @param[in]  table  表结构
        /// @param[in]  fields 待写入字段
        /// @param[out] error  可选的失败原因
        /// @return     true 通过；false 列不存在或值不符合列类型/约束
        bool ValidateTableFields(const QueryTable& table, const std::vector<DbFieldValue>& fields,
                                 std::string* error = nullptr) const;

        /// @brief 按表结构校验 DML 条件列和值（条件值为 NULL 时允许用于 IS NULL / IS NOT NULL）
        /// @param[in]  table      表结构
        /// @param[in]  conditions 条件列表
        /// @param[out] error      可选的失败原因
        /// @return     true 通过；false 列不存在或值不符合列类型/约束
        bool ValidateTableConditions(const QueryTable& table, const std::vector<DbCondition>& conditions,
                                     std::string* error = nullptr) const;

        /// @brief 查询指定表的结构与列约束
        /// @details 默认通过执行空结果集查询读取列元数据，后端可按需覆盖
        /// @param[in]  table 表名
        /// @return     表结构与列约束；表名非法或查询失败时返回空表
        virtual QueryTable QueryTableStructure(const std::string& table);

        /// @brief 查询当前数据库下的所有表名（由各后端实现）
        /// @param[out] names 表名列表
        /// @return true 查询成功；false 查询失败
        virtual bool QueryTableNames(std::vector<std::string>& names) = 0;

        /// @brief 将值转义为 SQL 字面量（nullopt 输出 NULL）；失败返回 false
        virtual bool QuoteValue(const DbValue& value, std::string& out) const = 0;

        /// @brief 各后端的原始查询实现（由基类 Query() 统一做开关检查）
        virtual QueryResult QueryImpl(const std::string& sql) = 0;

        /// @brief 各后端的无结果集执行实现（由基类 QueryNoReturn() 统一上报所属连接池）
        virtual bool QueryNoReturnImpl(const std::string& sql) = 0;

        bool TempConnect;         ///< 连接类型：true 临时连接
        std::time_t LastUsedTime; ///< 最后一次使用时间（Utils::Time 时间戳）
        bool Connecting = false;  ///< 是否已连接
        QueryTableMap tableStructures; ///< 当前数据库下所有表的结构（表名 -> 表结构）

    private:
        /// @brief 执行后端查询并将成功结果回报给所属连接池
        QueryResult QueryWithReport(const std::string& sql);

        /// @brief 执行无结果集 SQL，成功后按已知表名或原始 SQL 通知所属连接池
        bool ExecuteNoReturn(const std::string& sql, const std::string& modifiedTable);

        DbPool* ownerPool_ = nullptr; ///< 所属连接池；独立创建的连接为空
        bool ddlEnabled_ = true;      ///< 是否允许执行 DDL 接口
        bool rawQueryEnabled_ = true; ///< 是否允许直接使用 Query 执行裸 SQL
        bool forcePaginationEnabled_ = false; ///< 是否强制 Select 查询辅助接口携带分页参数
    };
} // namespace Sql
