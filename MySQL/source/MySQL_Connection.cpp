/// @file        MySQL_Connection.cpp
/// @brief       单条 MySQL 连接实现：建连、Ping、增删改查封装
/// @author      jyoushitou
/// @date        2026-10-24
/// @copyright   Copyright (c) 2026

#include "MySQL_Connection.h"

namespace Sql::MySQL
{
    namespace
    {
        /// @brief 将 MySQL 字段类型映射为通用数据类型枚举
        DbType MySqlTypeName(enum_field_types type)
        {
            switch (type)
            {
            case MYSQL_TYPE_DECIMAL:
            case MYSQL_TYPE_NEWDECIMAL:
                return DbType::Decimal;
            case MYSQL_TYPE_TINY:
                return DbType::Int8;
            case MYSQL_TYPE_SHORT:
                return DbType::Int16;
            case MYSQL_TYPE_LONG:
                return DbType::Int32;
            case MYSQL_TYPE_FLOAT:
                return DbType::Float;
            case MYSQL_TYPE_DOUBLE:
                return DbType::Double;
            case MYSQL_TYPE_NULL:
                return DbType::Null;
            case MYSQL_TYPE_TIMESTAMP:
            case MYSQL_TYPE_TIMESTAMP2:
                return DbType::DateTime;
            case MYSQL_TYPE_LONGLONG:
                return DbType::Int64;
            case MYSQL_TYPE_INT24:
                return DbType::Int32;
            case MYSQL_TYPE_DATE:
            case MYSQL_TYPE_NEWDATE:
                return DbType::Date;
            case MYSQL_TYPE_TIME:
            case MYSQL_TYPE_TIME2:
                return DbType::Time;
            case MYSQL_TYPE_DATETIME:
            case MYSQL_TYPE_DATETIME2:
                return DbType::DateTime;
            case MYSQL_TYPE_YEAR:
                return DbType::Int32;
            case MYSQL_TYPE_VARCHAR:
            case MYSQL_TYPE_VAR_STRING:
                return DbType::String;
            case MYSQL_TYPE_BIT:
                return DbType::Bit;
            case MYSQL_TYPE_JSON:
                return DbType::Json;
            case MYSQL_TYPE_ENUM:
                return DbType::String;
            case MYSQL_TYPE_SET:
                return DbType::String;
            case MYSQL_TYPE_TINY_BLOB:
                return DbType::Binary;
            case MYSQL_TYPE_MEDIUM_BLOB:
                return DbType::Binary;
            case MYSQL_TYPE_LONG_BLOB:
                return DbType::Binary;
            case MYSQL_TYPE_BLOB:
                return DbType::Binary;
            case MYSQL_TYPE_STRING:
                return DbType::String;
            case MYSQL_TYPE_GEOMETRY:
                return DbType::Other;
            default:
                return DbType::Other;
            }
        }

        /// @brief 字符串是否包含 NUL 字节
        bool ContainsNull(const std::string& value)
        {
            return value.find('\0') != std::string::npos;
        }
    } // namespace

    /// @brief      构造函数
    /// @param[in]  TempConnect true 临时连接；false 常驻连接
    /// @note       构造不发起网络连接，需再调用 Connect()
    Connection::Connection(bool TempConnect) : Sql::Connection(TempConnect)
    {

        Utils::Out::Release::outMsg("开始初始化连接");

        // 初始化状态
        Connecting = false;

        // 初始化conn指针
        conn = nullptr;

        // 刷新使用时间
        SetUpdateLastTime();

        Utils::Out::Release::outMsg("初始化连接完成");
    }

    /// @brief      析构函数
    /// @details    关闭已建立的连接，异常在内部吞掉
    Connection::~Connection()
    {
        Utils::Out::Release::outMsg("开始析构");
        try
        {
            // 直接关闭
            DisConnect();
        }
        catch (...)
        {
            Utils::Out::Release::outErr("有错误，析构失败");
        }
    }

    /// @brief      连接 MySQL
    /// @details    已连接时先断开；随后配置超时与自动重连并建立连接
    /// @param[in]  ip       数据库地址
    /// @param[in]  port     数据库端口
    /// @param[in]  user     数据库账号
    /// @param[in]  password 数据库密码
    /// @param[in]  db       数据库名
    /// @param[in]  TimeOut  连接超时（秒）
    /// @return     true 连接成功；false 失败（内部已关闭句柄）
    bool Connection::Connect(const std::string ip, const unsigned int port, const std::string user,
                             const std::string password, const std::string db, const unsigned int TimeOut)
    {
        Utils::Out::Release::outMsg("检查是否已有连接");

        // 判断是否连接
        if (Connecting)
        {
            Utils::Out::Release::outMsg("已有连接，关闭连接后再创建新连接");

            // 关闭连接
            DisConnect();
        }

        Utils::Out::Release::outMsg("开始连接");

        // 初始化句柄
        conn = mysql_init(nullptr);

        if (!conn)
        {
            Utils::Out::Release::outErr("MySQL连接失败请重连");
            return false;
        }

        // 设置连接超时时间
        mysql_options(conn, MYSQL_OPT_CONNECT_TIMEOUT, &TimeOut);

        // 设置自动重连
        bool reconnect = true;
        mysql_options(conn, MYSQL_OPT_RECONNECT, &reconnect);

        // 建立连接
        if (!mysql_real_connect(conn, ip.c_str(), user.c_str(), password.c_str(), db.c_str(), port, nullptr, 0))
        {
            // 连接失败的处理
            Utils::Out::Release::outErr("遇到错误：" + std::string(mysql_error(conn)));
            // 关闭连接
            mysql_close(conn);
            // 指针置空
            conn = nullptr;

            Utils::Out::Release::outMsg("取消连接");

            return false;
        }

        Utils::Out::Release::outMsg("连接到MySQL");

        // 设置字符串返回值
        mysql_set_character_set(conn, "utf8mb4");

        // 更新连接状态
        Connecting = true;

        // 更新连接状态
        SetUpdateLastTime();

        RefreshTableStructures();

        return true;
    }

    /// @brief      使用 Config 连接 MySQL
    bool Connection::Connect(const Config& config)
    {
        return Connect(config.host, config.port, config.user, config.password, config.database,
                       config.connectTimeoutSeconds);
    }

    /// @brief      断开连接
    /// @details    关闭句柄并清空状态，可重复调用
    /// @return     固定返回 true
    bool Connection::DisConnect()
    {
        Utils::Out::Release::outMsg("检查是否有连接");

        if (conn)
        {
            Utils::Out::Release::outMsg("有连接，关闭连接");
            // 关闭MySQL连接
            mysql_close(conn);
            // 重置conn
            conn = nullptr;
            Utils::Out::Release::outMsg("关闭连接成功");
        }
        else
        {
            Utils::Out::Release::outMsg("没有连接");
        }
        // 更新状态
        Connecting = false;
        tableStructures.clear();

        return true;
    }

    /// @brief      执行无返回结果的语句
    /// @param[in]  sql 完整 SQL
    /// @return     true 执行成功；false 未连接或执行失败
    bool Connection::QueryNoReturn(const std::string& sql)
    {
        Utils::Out::Release::outMsg("校验是否有连接");
        // 判断是否连接
        if (!Connecting || !conn)
        {
            Utils::Out::Release::outErr("MySQL数据库未连接，请先连接");
            return false;
        }

        Utils::Out::Release::outMsg("开始进行操作");

        // sql传入数据库（长度已知，直接使用 mysql_real_query，避免 strlen 扫描）
        if (mysql_real_query(conn, sql.data(), static_cast<unsigned long>(sql.size())) != 0)
        {
            Utils::Out::Release::outErr(mysql_error(conn));
            return false;
        }

        Utils::Out::Release::outMsg("操作完成");

        // 更新最后编辑时间
        SetUpdateLastTime();

        return true;
    }

    /// @brief      使用 MySQL 原生接口执行查询
    /// @param[in]  sql               完整 SQL
    /// @param[in]  allowNoResultSet  true 时无结果集视为成功，false 时视为失败
    /// @return     通用查询结果
    QueryResult Connection::ExecuteQuery(const std::string& sql, bool allowNoResultSet)
    {
        QueryResult result;

        if (!Connecting || !conn)
        {
            result.status = QueryStatus::NotConnected;
            result.error = "MySQL数据库未连接";
            Utils::Out::Release::outErr("MySQL数据库未连接");
            return result;
        }

        // 长度已知，直接使用 mysql_real_query，避免 mysql_query 内部的 strlen 扫描
        if (mysql_real_query(conn, sql.data(), static_cast<unsigned long>(sql.size())) != 0)
        {
            result.status = QueryStatus::Failed;
            result.error = mysql_error(conn);
            Utils::Out::Release::outErr(result.error);
            return result;
        }

        MYSQL_RES* res = mysql_store_result(conn);
        if (!res)
        {
            if (mysql_field_count(conn) > 0)
            {
                result.status = QueryStatus::Failed;
                result.error = mysql_error(conn);
                Utils::Out::Release::outErr(result.error);
                return result;
            }

            if (!allowNoResultSet)
            {
                result.status = QueryStatus::Failed;
                result.error = "MySQL 查询未返回结果集";
                Utils::Out::Release::outErr(result.error);
                return result;
            }

            SetUpdateLastTime();
            const char* info = mysql_info(conn);
            if (info != nullptr)
            {
                result.info = info;
            }
            result.ok = true;
            result.status = QueryStatus::Success;
            return result;
        }

        result = ConvertResult(res);
        SetUpdateLastTime();
        return result;
    }

    DbResult Connection::ExecuteNoResult(const std::string& sql)
    {
        if (!Connecting || !conn)
        {
            return DbResult::NotConnected;
        }

        if (mysql_real_query(conn, sql.data(), static_cast<unsigned long>(sql.size())) != 0)
        {
            Utils::Out::Release::outErr(mysql_error(conn));
            return DbResult::Failed;
        }

        SetUpdateLastTime();
        return DbResult::Success;
    }

    bool Connection::AppendValueLiteral(const DbValue& value, std::string& sql) const
    {
        if (!value.has_value())
        {
            sql += "NULL";
            return true;
        }
        if (!Connecting || !conn || ContainsNull(*value))
        {
            return false;
        }

        const std::size_t begin = sql.size();
        sql.push_back('\'');
        sql.resize(begin + value->size() * 2 + 2);
        const unsigned long length = mysql_real_escape_string(
            conn, sql.data() + begin + 1, value->data(), static_cast<unsigned long>(value->size()));
        sql.resize(begin + 1 + length);
        sql.push_back('\'');
        return true;
    }

    DbResult Connection::AppendConditionsSql(const std::vector<DbCondition>& conditions, std::string& sql) const
    {
        if (conditions.empty())
        {
            return DbResult::InvalidParam;
        }

        for (std::size_t i = 0; i < conditions.size(); ++i)
        {
            const DbCondition& condition = conditions[i];
            if (!ValidateIdentifier(condition.column) ||
                (condition.value.has_value() && ContainsNull(*condition.value)))
            {
                return DbResult::InvalidParam;
            }

            if (i != 0)
            {
                sql += " and ";
            }
            sql += condition.column;

            if (!condition.value.has_value())
            {
                if (condition.op == DbCompareOp::Equal)
                {
                    sql += " is null";
                }
                else if (condition.op == DbCompareOp::NotEqual)
                {
                    sql += " is not null";
                }
                else
                {
                    return DbResult::InvalidParam;
                }
                continue;
            }

            const char* op = nullptr;
            switch (condition.op)
            {
            case DbCompareOp::Equal:
                op = " = ";
                break;
            case DbCompareOp::NotEqual:
                op = " <> ";
                break;
            case DbCompareOp::Less:
                op = " < ";
                break;
            case DbCompareOp::LessEqual:
                op = " <= ";
                break;
            case DbCompareOp::Greater:
                op = " > ";
                break;
            case DbCompareOp::GreaterEqual:
                op = " >= ";
                break;
            case DbCompareOp::Like:
                op = " like ";
                break;
            default:
                return DbResult::InvalidParam;
            }

            sql += op;
            if (!AppendValueLiteral(condition.value, sql))
            {
                return DbResult::Failed;
            }
        }

        return DbResult::Success;
    }

    /// @brief      执行 SQL 并转换为通用结果集
    bool Connection::QuoteValue(const DbValue& value, std::string& out) const
    {
        if (!value.has_value())
        {
            out = "NULL";
            return true;
        }
        if (!Connecting || !conn)
        {
            return false;
        }

        std::string escaped(value->size() * 2 + 1, '\0');
        const unsigned long length = mysql_real_escape_string(
            conn, &escaped[0], value->data(), static_cast<unsigned long>(value->size()));
        escaped.resize(length);
        out = "'" + escaped + "'";
        return true;
    }

    QueryResult Connection::QueryImpl(const std::string& sql)
    {
        return ExecuteQuery(sql, true);
    }

    /// @brief      将 MySQL 原生结果集转换为通用 QueryResult（并释放结果集）
    QueryResult Connection::ConvertResult(MYSQL_RES* res)
    {
        QueryResult result;

        if (res == nullptr)
        {
            if (!Connecting || conn == nullptr)
            {
                result.status = QueryStatus::NotConnected;
                result.error = "MySQL 数据库未连接";
            }
            else
            {
                result.status = QueryStatus::Failed;
                const char* error = mysql_error(conn);
                result.error = (error != nullptr && *error != '\0') ? error : "MySQL 查询失败";
            }
            return result;
        }

        const unsigned int fields = mysql_num_fields(res);
        MYSQL_FIELD* fieldInfo = mysql_fetch_fields(res);
        result.data.table.columns.reserve(fields);
        result.data.table.formats.reserve(fields);
        result.data.table.constraints.reserve(fields);
        for (unsigned int i = 0; i < fields; ++i)
        {
            result.data.table.columns.emplace_back(fieldInfo[i].name ? fieldInfo[i].name : "");
            result.data.table.formats.emplace_back(MySqlTypeName(fieldInfo[i].type));

            QueryColumnConstraint constraint;
            const unsigned int flags = fieldInfo[i].flags;
            constraint.nullable = (flags & NOT_NULL_FLAG) == 0;
            constraint.primaryKey = (flags & PRI_KEY_FLAG) != 0;
            constraint.unique = (flags & UNIQUE_KEY_FLAG) != 0;
            constraint.autoIncrement = (flags & AUTO_INCREMENT_FLAG) != 0;
            constraint.unsignedType = (flags & UNSIGNED_FLAG) != 0;
            constraint.maxLength = static_cast<std::size_t>(fieldInfo[i].length);
            constraint.decimals = fieldInfo[i].decimals;
            if (fieldInfo[i].def != nullptr)
            {
                constraint.defaultValue.hasDefault = true;
                constraint.defaultValue.value = std::string(fieldInfo[i].def);
            }
            result.data.table.constraints.push_back(std::move(constraint));
        }

        result.data.rows.reserve(static_cast<std::size_t>(mysql_num_rows(res)));

        MYSQL_ROW row = nullptr;
        while ((row = mysql_fetch_row(res)) != nullptr)
        {
            unsigned long* lengths = mysql_fetch_lengths(res);
            QueryRow out;
            out.reserve(fields);
            for (unsigned int i = 0; i < fields; ++i)
            {
                if (row[i] == nullptr)
                {
                    out.emplace_back(std::nullopt);
                }
                else
                {
                    out.emplace_back(std::string(row[i], lengths ? lengths[i] : 0));
                }
            }
            result.data.rows.push_back(std::move(out));
        }

        const char* info = mysql_info(conn);
        if (info != nullptr)
        {
            result.info = info;
        }

        mysql_free_result(res);
        result.ok = true;
        result.status = QueryStatus::Success;
        return result;
    }

    /// @brief      检查连接是否可用
    /// @details    向 MySQL 发送 ping；失败时把连接状态置为未连接
    /// @return     true 连接正常；false 未连接或 ping 失败
    bool Connection::Ping()
    {
        if (!conn || !Connecting)
        {
            // 本来就无连接
            return false;
        }

        // 发送ping指令给MySQL
        if (mysql_ping(conn) != 0)
        {
            Utils::Out::Release::outErr(mysql_error(conn));

            // 更新连接状态
            Connecting = false;

            return false;
        }

        return true;
    }

    /// @brief      全表查询
    /// @param[in]  columns 列名，如 "id,name"
    /// @param[in]  tables  表名
    /// @return     通用查询结果
    QueryResult Connection::Select(const std::string& columns, const std::string& tables, const QueryPage& page)
    {
        QueryResult result;
        if (!CheckRawQueryEnabled(result, "Select"))
        {
            return result;
        }
        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return ExecuteQuery("select " + columns + " from " + tables + pagination + ";", false);
    }

    /// @brief      安全全表查询（列名列表与单个表名）
    /// @param[in]  columns 列名列表，仅允许单个 "*" 表示全部列
    /// @param[in]  table   单个表名
    /// @param[in]  page    分页参数
    /// @return     通用查询结果
    QueryResult Connection::Select(const std::vector<std::string>& columns, const std::string& table,
                                   const QueryPage& page)
    {
        QueryResult result;
        if (columns.empty())
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string columnList;
        if (columns.size() == 1 && columns[0] == "*")
        {
            columnList = "*";
        }
        else
        {
            std::size_t totalLength = 0;
            for (const std::string& column : columns)
            {
                if (!ValidateIdentifier(column))
                {
                    result.status = QueryStatus::InvalidParam;
                    result.error = "查询参数校验失败";
                    return result;
                }
                totalLength += column.size() + 2;
            }

            columnList.reserve(totalLength);
            for (std::size_t i = 0; i < columns.size(); ++i)
            {
                if (i != 0)
                {
                    columnList += ", ";
                }
                columnList += columns[i];
            }
        }

        if (!ValidateIdentifier(table))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return ExecuteQuery("select " + columnList + " from " + table + pagination + ";", false);
    }

    /// @brief      安全全表查询（逗号分隔列名与单个表名）
    /// @param[in]  columns 列名，如 "id,name"；支持 "*"
    /// @param[in]  table   单个表名
    /// @param[in]  page    分页参数
    /// @return     通用查询结果
    QueryResult Connection::SelectSafe(const std::string& columns, const std::string& table,
                                       const QueryPage& page)
    {
        QueryResult result;
        if (!ValidateIdentifierList(columns, true) || !ValidateIdentifier(table))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return ExecuteQuery("select " + columns + " from " + table + pagination + ";", false);
    }

    /// @brief      带一个条件的查询
    /// @param[in]  columns 列名
    /// @param[in]  tables  表名
    /// @param[in]  where   条件表达式，如 "id=1"
    /// @return     通用查询结果
    QueryResult Connection::SelectWhere(const std::string& columns, const std::string& tables, const std::string& where,
                                        const QueryPage& page)
    {
        QueryResult result;
        if (!CheckRawQueryEnabled(result, "SelectWhere"))
        {
            return result;
        }
        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return ExecuteQuery(
            "select " + columns + " from " + tables + " where " + where + pagination + ";", false);
    }

    /// @brief      带安全条件的查询（条件值由适配组件转义）
    QueryResult Connection::SelectWhere(const std::string& columns, const std::string& tables,
                                        const std::vector<DbCondition>& conditions, const QueryPage& page)
    {
        QueryResult result;
        if (!ValidateIdentifier(tables) || !ValidateIdentifierList(columns, true))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string where;
        const DbResult conditionStatus = BuildConditionsSql(conditions, where);
        if (conditionStatus != DbResult::Success)
        {
            result.status =
                conditionStatus == DbResult::InvalidParam ? QueryStatus::InvalidParam : QueryStatus::Failed;
            result.error = "查询条件校验失败";
            return result;
        }

        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return ExecuteQuery(
            "select " + columns + " from " + tables + " where " + where + pagination + ";", false);
    }

    /// @brief      模糊查询
    /// @param[in]  columns 列名
    /// @param[in]  tables  表名
    /// @param[in]  where   条件列
    /// @param[in]  value   匹配值，如 "'%abc%'"
    /// @return     通用查询结果
    /// @warning    不做转义，外部输入请先自行转义
    QueryResult Connection::SelectLike(const std::string& columns, const std::string& tables,
                                       const std::string& where, const std::string& value, const QueryPage& page)
    {
        QueryResult result;
        if (!CheckRawQueryEnabled(result, "SelectLike"))
        {
            return result;
        }
        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return ExecuteQuery(
            "select " + columns + " from " + tables + " where " + where + " like " + value + pagination + ";",
            false);
    }

    /// @brief      带安全 LIKE 条件的查询（条件值由适配组件转义）
    QueryResult Connection::SelectLike(const std::string& columns, const std::string& tables,
                                       const DbCondition& condition, const QueryPage& page)
    {
        QueryResult result;
        if (condition.op != DbCompareOp::Like)
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "SelectLike 条件运算符必须为 LIKE";
            return result;
        }
        if (!ValidateIdentifier(tables) || !ValidateIdentifierList(columns, true))
        {
            result.status = QueryStatus::InvalidParam;
            result.error = "查询参数校验失败";
            return result;
        }

        std::string where;
        const DbResult conditionStatus = BuildConditionsSql(std::vector<DbCondition>{condition}, where);
        if (conditionStatus != DbResult::Success)
        {
            result.status =
                conditionStatus == DbResult::InvalidParam ? QueryStatus::InvalidParam : QueryStatus::Failed;
            result.error = "查询条件校验失败";
            return result;
        }

        std::string pagination;
        if (!BuildPaginationSql(page, pagination, result))
        {
            return result;
        }
        return ExecuteQuery(
            "select " + columns + " from " + tables + " where " + where + pagination + ";", false);
    }

    /// @brief 查询当前数据库中的所有表名
    bool Connection::QueryTableNames(std::vector<std::string>& names)
    {
        names.clear();
        QueryResult result = QueryImpl(
            "select table_name from information_schema.tables "
            "where table_schema = database() and table_type = 'BASE TABLE' order by table_name;");
        if (!result.ok)
        {
            return false;
        }

        names.reserve(result.data.rows.size());
        for (const QueryRow& row : result.data.rows)
        {
            if (!row.empty() && row[0].has_value() && !row[0]->empty())
            {
                names.push_back(*row[0]);
            }
        }
        return true;
    }

    /// @brief      插入一行数据
    DbResult Connection::Insert(const std::string& table, const std::vector<DbFieldValue>& fields)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!ValidateIdentifier(table) || fields.empty())
        {
            return DbResult::InvalidParam;
        }

        std::size_t reserveSize = 32 + table.size();
        for (const DbFieldValue& field : fields)
        {
            if (!ValidateIdentifier(field.column) ||
                (field.value.has_value() && ContainsNull(*field.value)))
            {
                return DbResult::InvalidParam;
            }
            reserveSize += field.column.size() + 2;
            reserveSize += field.value.has_value() ? field.value->size() * 2 + 2 : 4;
        }

        std::string sql;
        sql.reserve(reserveSize);
        sql += "insert into ";
        sql += table;
        sql += " (";
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            if (i != 0)
            {
                sql += ", ";
            }
            sql += fields[i].column;
        }
        sql += ") values (";
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            if (i != 0)
            {
                sql += ", ";
            }
            if (!AppendValueLiteral(fields[i].value, sql))
            {
                return DbResult::Failed;
            }
        }
        sql += ");";
        return ExecuteNoResult(sql);
    }

    /// @brief      更新满足条件的数据
    DbResult Connection::Update(const std::string& table, const std::vector<DbFieldValue>& fields,
                                const std::vector<DbCondition>& conditions)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!ValidateIdentifier(table) || fields.empty())
        {
            return DbResult::InvalidParam;
        }

        std::size_t reserveSize = 40 + table.size();
        for (const DbFieldValue& field : fields)
        {
            if (!ValidateIdentifier(field.column) ||
                (field.value.has_value() && ContainsNull(*field.value)))
            {
                return DbResult::InvalidParam;
            }
            reserveSize += field.column.size() + 4;
            reserveSize += field.value.has_value() ? field.value->size() * 2 + 2 : 4;
        }

        std::string sql;
        sql.reserve(reserveSize);
        sql += "update ";
        sql += table;
        sql += " set ";
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            if (i != 0)
            {
                sql += ", ";
            }
            sql += fields[i].column;
            sql += " = ";
            if (!AppendValueLiteral(fields[i].value, sql))
            {
                return DbResult::Failed;
            }
        }
        sql += " where ";
        const DbResult conditionStatus = AppendConditionsSql(conditions, sql);
        if (conditionStatus != DbResult::Success)
        {
            return conditionStatus;
        }
        return ExecuteNoResult(sql);
    }

    /// @brief      删除表内全部数据
    DbResult Connection::Delete(const std::string& table)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!ValidateIdentifier(table))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(16 + table.size());
        sql += "delete from ";
        sql += table;
        return ExecuteNoResult(sql);
    }

    /// @brief      按条件删除数据
    DbResult Connection::DeleteWhere(const std::string& table, const std::vector<DbCondition>& conditions)
    {
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }
        if (!ValidateIdentifier(table))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(32 + table.size());
        sql += "delete from ";
        sql += table;
        sql += " where ";
        const DbResult conditionStatus = AppendConditionsSql(conditions, sql);
        if (conditionStatus != DbResult::Success)
        {
            return conditionStatus;
        }
        return ExecuteNoResult(sql);
    }

    /// @brief      创建表
    DbResult Connection::Create(const std::string& table, const std::string& definition)
    {
        if (!ValidateIdentifier(table) || definition.empty() || ContainsNull(definition))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(24 + table.size() + definition.size());
        sql += "create table ";
        sql += table;
        sql += " (";
        sql += definition;
        sql += ");";
        return ExecuteDDL(sql);
    }

    /// @brief      修改表结构
    DbResult Connection::Alter(const std::string& table, const std::string& action)
    {
        if (!ValidateIdentifier(table) || action.empty() || ContainsNull(action))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(20 + table.size() + action.size());
        sql += "alter table ";
        sql += table;
        sql += " ";
        sql += action;
        sql += ";";
        return ExecuteDDL(sql);
    }

    /// @brief      删除表
    DbResult Connection::Drop(const std::string& table)
    {
        if (!ValidateIdentifier(table))
        {
            return DbResult::InvalidParam;
        }

        std::string sql;
        sql.reserve(14 + table.size());
        sql += "drop table ";
        sql += table;
        sql += ";";
        return ExecuteDDL(sql);
    }

    /// @brief      执行 DDL 语句
    DbResult Connection::ExecuteDDL(const std::string& sql)
    {
        if (!IsDDLEnabled())
        {
            Utils::Out::Release::outErr("DDL 接口已禁用，拒绝执行 DDL");
            return DbResult::Disabled;
        }
        if (sql.empty() || ContainsNull(sql))
        {
            return DbResult::InvalidParam;
        }
        if (!IsConnected())
        {
            return DbResult::NotConnected;
        }

        const DbResult result = ExecuteNoResult(sql);
        if (result == DbResult::Success)
        {
            RefreshTableStructures();
        }
        return result;
    }

} // namespace Sql::MySQL
