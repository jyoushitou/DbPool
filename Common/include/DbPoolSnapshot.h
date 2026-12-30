/// @file        Common/include/DbPoolSnapshot.h
/// @brief       数据库快照驱动接口与通用跨引擎快照引擎
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#pragma once

#include <any>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "Connection.h"
#include "DbPoolBackup.h"
#include "QueryTable.h"

namespace Sql::Detail
{
    /// @brief 数据库快照中需要复制的表
    struct SnapshotColumn
    {
        std::string name;                     ///< 列名
        DbType type = DbType::Unknown;        ///< 通用数据类型
        std::string nativeType;               ///< 源数据库声明的类型（保留供诊断和同引擎转换）
        bool builtInType = true;              ///< nativeType 是否为源数据库内置类型；false 时同引擎也使用通用类型
        bool nullable = true;                 ///< 是否允许 NULL
        bool primaryKey = false;              ///< 是否属于主键
        bool autoIncrement = false;           ///< 是否自增
        bool unsignedType = false;            ///< 是否为无符号整数
        std::size_t length = 0;               ///< 字符/二进制长度；0 表示未指定
        std::size_t precision = 0;            ///< 数值精度；0 表示未指定
        unsigned int scale = 0;               ///< 数值小数位
        bool hasDefault = false;              ///< 是否存在列默认值
        bool defaultIsExpression = false;     ///< true 表示 defaultExpression 是表达式
        QueryDefaultValue defaultValue;       ///< 字面量默认值
        std::string defaultExpression;        ///< 表达式默认值（如 CURRENT_TIMESTAMP）
    };

    /// @brief 唯一约束
    struct SnapshotUniqueKey
    {
        std::string name;                 ///< 源约束名，目标端可重新生成
        std::vector<std::string> columns; ///< 列名列表
    };

    /// @brief 索引
    struct SnapshotIndex
    {
        std::string name;                 ///< 源索引名，目标端可重新生成
        std::vector<std::string> columns; ///< 列名列表
        bool unique = false;              ///< 是否唯一索引
    };

    /// @brief 表结构
    struct SnapshotTable
    {
        std::string schema;                      ///< schema 名；无 schema 的数据库为空
        std::string name;                        ///< 表名
        std::vector<SnapshotColumn> columns;     ///< 列列表（含类型与默认值）
        std::vector<std::string> primaryKey;     ///< 主键列（按主键顺序）
        std::vector<SnapshotUniqueKey> uniqueKeys; ///< 唯一约束
        std::vector<SnapshotIndex> indexes;      ///< 非主键索引（包括非约束唯一索引）
    };

    /// @brief 同引擎额外复制的数据库对象类型
    enum class SnapshotObjectKind
    {
        View,      ///< 视图
        Trigger,   ///< 触发器
        Procedure, ///< 存储过程
        Function,  ///< 函数
        Event      ///< 事件（MySQL）
    };

    /// @brief 同引擎额外复制的数据库对象
    struct SnapshotObject
    {
        SnapshotObjectKind kind = SnapshotObjectKind::View; ///< 对象类型
        std::string schema;                                  ///< schema 名
        std::string name;                                    ///< 对象名
        std::string definition;                              ///< 可直接在目标库执行的原始定义
    };

    /// @brief 目标快照的创建结果
    enum class SnapshotCreateResult
    {
        Success,       ///< 创建成功
        AlreadyExists, ///< 目标名称已存在，可换后缀重试
        Failed         ///< 创建失败
    };

    /// @class       DbPoolSnapshotDriver
    /// @brief       单个数据库适配器的数据库快照驱动
    /// @details     适配组件负责提取源库元数据、按目标数据库语法生成 DDL 与字面量、创建/列举/删除独立目标库；
    ///              核心引擎负责调度、事务快照、跨引擎表名映射、分批写入、保留策略、失败清理与告警。
    ///              驱动由适配组件注册，按 Name() 查找；目标适配器必须已被加载并注册。
    class DbPoolSnapshotDriver
    {
    public:
        virtual ~DbPoolSnapshotDriver() = default;

        /// @brief 返回适配器名称（sqlite / mysql / postgresql / sqlserver）
        virtual std::string Name() const = 0;

        /// @brief 校验连接配置是否为当前适配器的 Config 且包含必要字段
        virtual bool ValidateConfig(const std::any& connectionConfig, std::string& error) const = 0;

        /// @brief 使用连接配置建立独立连接（不归 DbPool 管理）
        virtual std::shared_ptr<Connection> Connect(const std::any& connectionConfig, std::string& error) const = 0;

        /// @brief 判断源连接与目标连接是否实际指向同一数据库服务器/存储，用于拒绝不具备独立性的目标
        virtual bool IsSameSourceAndTarget(const std::any& sourceConfig, const std::any& targetConfig) const = 0;

        /// @brief 在源连接上开启一致性只读快照
        virtual bool BeginSnapshot(Connection& connection, std::string& error) const = 0;

        /// @brief 结束源连接快照；commit 为 false 时回滚
        virtual bool EndSnapshot(Connection& connection, bool commit, std::string& error) const = 0;

        /// @brief 提取当前数据库的全部用户表结构
        virtual bool ExtractTables(Connection& connection, std::vector<SnapshotTable>& tables,
                                   std::vector<std::string>& warnings, std::string& error) const = 0;

        /// @brief 提取当前数据库的全部同引擎可复制对象（视图、触发器、例程等）
        virtual bool ExtractObjects(Connection& connection, std::vector<SnapshotObject>& objects,
                                    std::string& error) const = 0;

        /// @brief 生成读取一张表全部列的 SELECT SQL；二进制列需编码为十六进制字符串，布尔列编码为 0/1
        virtual std::string BuildDataSelectSql(const SnapshotTable& table, const std::string& schema,
                                               const std::string& name) const = 0;

        /// @brief 按当前数据库语法引用标识符
        virtual std::string QuoteIdentifier(const std::string& identifier) const = 0;

        /// @brief 目标数据库是否支持 schema
        virtual bool TargetSupportsSchemas() const = 0;

        /// @brief 目标数据库的默认 schema；不支持 schema 的适配器返回空
        virtual std::string TargetDefaultSchema() const = 0;

        /// @brief 生成创建非默认 schema 的 SQL；无需创建时返回空
        virtual std::string BuildCreateSchemaSql(const std::string& schema) const = 0;

        /// @brief 目标适配器允许的最大标识符长度（按适配器规则）
        virtual std::size_t MaxIdentifierLength() const = 0;

        /// @brief 生成 CREATE TABLE SQL
        /// @param[in]  table        源表结构与列元数据
        /// @param[in]  targetSchema 目标 schema（不支持 schema 时为空）
        /// @param[in]  targetTable  目标表名
        /// @param[in]  sameEngine   源与目标是否为同一适配器
        /// @param[out] warnings     类型或默认值无法完全映射时的告警
        virtual std::string BuildCreateTableSql(const SnapshotTable& table, const std::string& targetSchema,
                                               const std::string& targetTable, bool sameEngine,
                                               std::vector<std::string>& warnings) const = 0;

        /// @brief 生成 CREATE INDEX SQL；ordinal 在整个快照内唯一，可用于生成目标索引名
        virtual std::string BuildCreateIndexSql(const SnapshotTable& table, const SnapshotIndex& index,
                                               const std::string& targetSchema, const std::string& targetTable,
                                               std::size_t ordinal, bool sameEngine,
                                               std::vector<std::string>& warnings) const = 0;

        /// @brief 将单个已编码的数据值转换为目标 SQL 字面量；value 为空指针表示 NULL
        virtual bool QuoteValueForSnapshot(const SnapshotColumn& column, const std::string* value,
                                           bool sameEngine, std::string& output) const = 0;

        /// @brief 装载某张表数据前的目标端准备（例如 SQL Server 开启 IDENTITY_INSERT）
        virtual bool BeginTableLoad(Connection& connection, const std::string& schema, const std::string& table,
                                    const SnapshotTable& sourceTable, std::string& error) const = 0;

        /// @brief 装载某张表数据后的目标端收尾（例如 PostgreSQL 调整自增序列）
        virtual bool EndTableLoad(Connection& connection, const std::string& schema, const std::string& table,
                                  const SnapshotTable& sourceTable, std::string& error) const = 0;

        /// @brief 创建带时间戳的独立目标数据库（SQLite 为独立快照文件），并返回连接到它的连接
        virtual SnapshotCreateResult CreateSnapshot(const std::any& targetConfig, const std::string& name,
                                                    std::shared_ptr<Connection>& target, std::string& output,
                                                    std::string& error) const = 0;

        /// @brief 列出目标数据源中由快照引擎创建的数据库/快照文件名称（不含 SQLite 扩展名）
        virtual bool ListSnapshots(const std::any& targetConfig, std::vector<std::string>& names,
                                   std::string& error) const = 0;

        /// @brief 删除指定名称的快照数据库/文件
        virtual bool DropSnapshot(const std::any& targetConfig, const std::string& name, std::string& error) const = 0;
    };

    /// @brief 生成一批 INSERT SQL，供数据库目标引擎和 SQL Server 文件备份脚本复用
    std::string BuildSnapshotInsertSql(const DbPoolSnapshotDriver& targetDriver, const SnapshotTable& sourceTable,
                                       const std::string& targetSchema, const std::string& targetTable,
                                       const std::vector<QueryRow>& rows, std::size_t begin, std::size_t end,
                                       bool sameEngine);

    /// @brief      执行一次数据库快照备份
    /// @param[in]  sourceAdapterName 源适配器名称
    /// @param[in]  source            备份源结构
    /// @param[in]  config            备份配置（读取 targetDatabaseType、targetConnectionConfig 与 maxBackups）
    /// @param[out] output            成功时返回目标数据库名；SQLite 目标返回快照文件路径
    /// @param[out] warnings          跨引擎跳过对象等告警
    /// @param[out] error             失败原因
    /// @return     true 成功；false 失败（已尽力清理本次创建的目标库）
    bool RunDatabaseSnapshot(const std::string& sourceAdapterName, const DbPoolBackupSource& source,
                             const DbPoolBackupConfig& config, std::string& output,
                             std::vector<std::string>& warnings, std::string& error);
} // namespace Sql::Detail
