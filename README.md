# DbPool — 通用数据库连接池核心 + 可插拔数据库适配组件（1 + n）

> 1 个不依赖任何数据库客户端的通用连接池核心组件（`dbpool` / `dbpool::core`），
> 加上 MySQL / SQLite / PostgreSQL / SQL Server 四个可独立安装的适配组件；只装自己用到的数据库即可。

![C++](https://img.shields.io/badge/C++-17-%2300599C?style=flat-square&logo=c%2B%2B)
![MySQL](https://img.shields.io/badge/MySQL-8-%234479A1?style=flat-square&logo=mysql)
![SQLite](https://img.shields.io/badge/SQLite-3-%23003B57?style=flat-square&logo=sqlite)
![PostgreSQL](https://img.shields.io/badge/PostgreSQL-18-%23336791?style=flat-square&logo=postgresql)
![SQL Server](https://img.shields.io/badge/SQL%20Server-ODBC-CC2927?style=flat-square&logo=microsoftsqlserver)

---

## 📖 概述

DbPool 将数据库访问拆成**通用单连接接口**、四个**单连接封装**和一个以 `Connection` 为抽象、
通过连接类型模板参数接入具体后端的**通用连接池 `DbPool`**，只对数据库官方 C API 做薄封装：

- **1 + n 组件拆分**：核心组件 `dbpool` 只含通用连接池和 `Connection`、`ConnectionConfig`、`QueryResult`、
  `QueryTable`、`DbPoolConfig`、`DbPoolBackupConfig`、`DbPoolBackupStatus`、`DbPoolBackupSource`、
  `DbPoolBackupSourceType`、`DbPoolBackupBase`、`DbPoolCacheConfig`
  等公共接口与类型，
  不依赖任何数据库客户端；
  `dbpool-mysql`、`dbpool-sqlite`、`dbpool-postgresql`、`dbpool-sqlserver`
  各自是独立的 CMake 组件与链接目标，只依赖对应数据库的客户端库。
- **通用层**（[Common/include](Common/include)）：`Sql::Connection` 约定
  `Ping / QueryNoReturn / Query`、连接状态（`IsConnected()`）、临时连接标记与最后使用时间，并提供 `Insert / Update / Delete / DeleteWhere`
  通用 DML 接口和 `Create / Alter / Drop / ExecuteDDL` 通用 DDL 接口；`Sql::QueryResult` 提供
  与数据库无关的查询结果（`data` 是 `Sql::QueryData`，包含 `table` 表结构与列约束以及 `rows` 数据行）；`Sql::DbPoolConfig` 保存连接池配置；
  `Sql::ConnectionConfig` 保存地址、端口、账号、密码、数据库名和建连超时。
  MySQL / PostgreSQL / SQL Server 的 `Config` 继承 `Sql::ConnectionConfig`，只补充各自专属选项；
  SQLite 使用独立的路径配置。
- **单连接封装**（根目录 `MySQL/`、`SQLite/`、`PostgreSQL/`、`SQLServer/`）：分别提供
  `Sql::MySQL::Connection`、`Sql::SQLite::Connection`、`Sql::PostgreSQL::Connection`、
  `Sql::SQLServer::Connection`，直接调用 MySQL C API / SQLite3 C API / libpq C API /
  ODBC C API 建立连接并执行 SQL。
- **通用连接池**（`source/include/DbPool.h` / `source/source/DbPool*.cpp`）：`Sql::DbPool` 完成预创建、
  等待队列、空闲回收与 Ping 失败重建；`init<TConnection>(poolConfig, connectionConfig)` 指定后端连接类型和配置，
  连接池采用懒汉单例，空闲连接由池强持有，借出期间只保存 `weak_ptr`，并通过 `GetConnection()` 返回 `shared_ptr`。

> `Sql::Connection` 是通用单连接基类；各数据库的连接类型为 `Sql::MySQL::Connection`、
> `Sql::SQLite::Connection`、`Sql::PostgreSQL::Connection`、`Sql::SQLServer::Connection`。

---

## 🏗️ 架构设计

```
                    Sql::Connection / Sql::QueryResult
                         （Common/include 通用单连接层）
             ┌──────────────────────┼─────────────────────────┐
             ▼                      ▼                         ▼
   Sql::MySQL::Connection  Sql::SQLite::Connection  Sql::PostgreSQL::Connection
     mysql_init /           sqlite3_open_v2 /          PQconnectdbParams /
     mysql_real_connect     sqlite3_prepare_v2         PQexec
                       Sql::SQLServer::Connection（ODBC）
                         SQLDriverConnect / SQLExecDirect

```

---

## ✨ 功能特性

- 🗄️ **通用连接池 DbPool** — 以 `Connection` 和模板连接类型为接口，完成预创建、等待队列限流、空闲回收与 Ping 失败重建
- ⚡ **快捷查询** — `DbPool::Query(sql)` 先查统一缓存，未命中再自动借出并归还连接；`DbPool::QueryNoReturn(sql)`
  用于不返回结果集的 SQL
- 🔥 **热点表统计（默认启用）** — `DbPool` 按最近修改频率选择热点表；`SelectCachedRow` 仅在这些表上使用统一缓存。
  缓存写接口和连接池管理的连接成功写入都会清空统一缓存，能确定目标表的写入还会更新修改频率
- 🧠 **统一 SELECT 缓存（默认启用，按行保存）** — `DbPool::Query`、借出的 `Connection` 与热点表的 `SelectCachedRow`
  共用一份以 SQL 文本为键的缓存；所有条目共享容量、LRU 和默认 24 小时滑动 TTL
- 💾 **通用备份接口（默认关闭，四个适配组件均支持两种形式）** — 可仅生成备份文件、仅把整库快照写入独立目标数据库，
  或两者同时执行。文件备份：SQLite 在线备份 API、MySQL `mysqldump`、PostgreSQL `pg_dump`、SQL Server T-SQL 脚本；
  数据库快照通过统一跨引擎引擎写入另一个数据源，按时间戳创建独立备份数据库，并按 `maxBackups`、全局数量上限
  和保留时长清理历史快照。
  未注册备份组件时启动备份会抛出 `std::runtime_error`
- 📦 **1 + n 独立组件** — 核心连接池 `dbpool::core` 无数据库依赖；每个数据库适配组件只携带自己的客户端依赖
- 🧩 **四个单连接封装** — MySQL、SQLite、PostgreSQL、SQL Server 各自封装官方 C API / ODBC 的连接、Ping 与查询
- 🔌 **通用单连接接口** — `Connection` 统一 `Ping / QueryNoReturn / Query`，`Query` 返回通用 `QueryResult`
- 🧾 **统一查询结果** — `Query(sql)` 返回 `Sql::QueryResult`（`data` 为 `Sql::QueryData`，包含 `table` 表结构与列约束和 `rows` 二维数据行，`status` 为 `Sql::QueryStatus` 状态码，另含 `ok`、错误与附加信息）

---

## 📁 目录结构

```
DbPool/
├── CMakeLists.txt                     # 顶层工程
├── Common/                            # ★ 通用层
│   ├── include/
│   │   ├── Common.h                  # 公共基础类型：状态、字段类型、值、条件、分页
│   │   ├── Connection.h              # 通用连接基类
│   │   ├── DbPoolBackup.h            # 通用备份配置、状态、源结构与组件基类
│   │   ├── DbPoolSnapshot.h          # 数据库快照驱动接口与注册表（公共头）
│   │   ├── DbPoolCache.h             # 统一缓存与热点表统计配置
│   │   ├── DbPoolConfig.h            # 连接配置、连接池配置与返回结果
│   │   ├── QueryResult.h             # 查询行、查询数据与通用查询结果
│   │   └── QueryTable.h              # 表结构、列约束、列默认值与表结构映射
│   └── source/                       # Connection.cpp / DbPoolBackupBase.cpp / DbPoolProcess.cpp / DbPoolSnapshot.cpp
├── MySQL/                             # ★ MySQL 单连接与备份组件实现
│   ├── include/                       # MySQL_Connection.h / MySQL_Backup.h
│   └── source/                        # MySQL_Connection.cpp / MySQL_Backup.cpp / MySQL_Snapshot.cpp
├── SQLite/                            # ★ SQLite 单连接与备份组件实现
│   ├── include/                       # SQLite_Connection.h / SQLite_Backup.h
│   └── source/                        # SQLite_Connection.cpp / SQLite_Backup.cpp / SQLite_Snapshot.cpp
├── PostgreSQL/                        # ★ PostgreSQL 单连接与备份组件实现
│   ├── include/                       # PostgreSQL_Connection.h / PostgreSQL_Backup.h
│   └── source/                        # PostgreSQL_Connection.cpp / PostgreSQL_Backup.cpp / PostgreSQL_Snapshot.cpp
├── SQLServer/                         # ★ SQL Server 单连接（ODBC C API）
│   ├── include/                       # SQLServer_Connection.h / SQLServer_Backup.h
│   └── source/                        # SQLServer_Connection.cpp / SQLServer_Backup.cpp / SQLServer_Snapshot.cpp
├── example/                           # 演示程序与测试（dbpool_demo / dbpool_smoke / mysql_backup_smoke / sqlite_smoke / sqlite_backup_smoke / backup_unavailable_smoke / cache_smoke / postgresql_smoke / postgresql_backup_smoke / sqlserver_smoke / dbpool_pool_smoke）
├── cmake/                             # DbPoolLibrary.cmake / 查找模块 / 1+n 组件配置模板
├── ports/jyoushitou-dbpool/           # vcpkg 覆盖端口（features: mysql/sqlite/postgresql/sqlserver）
├── source/                            # ★ 通用连接池核心
│   ├── include/                       # DbPool.h / DbPoolProcess.h（内部子进程工具）
│   └── source/                        # DbPool.cpp（生命周期）/ DbPoolBackup.cpp（备份调度）
│                                      # DbPoolCache.cpp（缓存）/ DbPoolQuerySupport.cpp（SQL 解析与主键辅助）
└── README.md
```

---

## 🚀 快速开始

### 依赖

**核心组件（必需）**

- C++17 编译器
- vcpkg 组件 `jyoushitou-utils`（导入目标 `jyoushitou::Utils`）—— 统一的日志/IO 组件
- 核心组件 `dbpool` 不依赖任何数据库客户端，**只使用通用连接池时不需要安装任何数据库**

**数据库适配组件（按需选择，至少安装一个才能连接数据库）**

- MySQL 适配：MySQL 8.0 客户端（含 `include/mysql.h` 与 `lib/libmysql.lib`），或 vcpkg 的 `libmysql` 端口
- MySQL 备份：`mysqldump`（MySQL 客户端工具），需在 `PATH` 中或通过 `MySQL::Config::mysqldumpPath` 指定
- SQLite 适配：vcpkg 组件 `sqlite3`（导入目标 `unofficial::sqlite3::sqlite3`）
- PostgreSQL 适配：`libpq`（如 `vcpkg install libpq:x64-windows`）
- PostgreSQL 备份：`pg_dump`（PostgreSQL 客户端工具），需在 `PATH` 中或通过 `PostgreSQL::Config::pgDumpPath` 指定
- SQL Server 适配：ODBC SDK + SQL Server ODBC 驱动；Windows SDK 自带 `sql.h` / `sqlext.h` /
  `odbc32.lib`，运行时需要安装 Microsoft ODBC Driver 17/18 for SQL Server（或通过 `connectionString` 指定其他 ODBC 驱动）

```bash
# 公共依赖
vcpkg install jyoushitou-utils:x64-windows --overlay-ports=<Utils仓库>/ports

# 按需安装数据库客户端（示例：只用 MySQL；系统已装 MySQL 客户端时可跳过）
vcpkg install libmysql:x64-windows
# 其他适配按需：sqlite3 / libpq；SQL Server 使用系统 ODBC SDK

# 或者直接安装本仓库端口，用 features 选择需要的适配组件：
vcpkg install "jyoushitou-dbpool[mysql]:x64-windows" ^
  --overlay-ports=<本仓库>/ports ^
  --overlay-ports=<Utils仓库>/ports
# 组合示例：jyoushitou-dbpool[mysql,sqlite]、jyoushitou-dbpool[postgresql]、jyoushitou-dbpool[sqlserver]
```

### 构建

```bash
cmake -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
```

默认会分别尝试查找四种数据库客户端，并自动跳过未安装的适配组件；也可以显式只构建需要的适配组件，例如只用 MySQL：

```bash
cmake -B build -G "Visual Studio 18 2026" -A x64 -DDBPOOL_BUILD_SQLITE=OFF -DDBPOOL_BUILD_POSTGRESQL=OFF -DDBPOOL_BUILD_SQLSERVER=OFF
```

产物：

- `build/Release/dbpool_core.lib` + `dbpool_core.dll` —— 核心连接池（Linux 为 `libdbpool_core.so`）
- `build/Release/dbpool_mysql.lib` + `dbpool_mysql.dll` —— MySQL 适配组件；其他已构建的适配组件为
  `dbpool_sqlite` / `dbpool_postgresql` / `dbpool_sqlserver`（各自独立 DLL / 静态库）
- `build/example/Release/dbpool_demo.exe` —— **独立可运行的演示程序**（仅当 MySQL 适配组件已构建）
- `DBPOOL_BUILD_TESTS=ON` 时，`dbpool_backup_unavailable_smoke`（仅链接核心）、`dbpool_smoke` /
  `dbpool_mysql_backup_smoke` / `dbpool_mysql_snapshot_cross_smoke` / `dbpool_sqlite_smoke` /
  `dbpool_sqlite_backup_smoke` / `dbpool_sqlite_snapshot_smoke` / `dbpool_cache_smoke` / `dbpool_pool_smoke` /
  `dbpool_postgresql_smoke` / `dbpool_postgresql_backup_smoke` / `dbpool_postgresql_snapshot_cross_smoke` /
  `dbpool_sqlserver_smoke` / `dbpool_sqlserver_backup_smoke`（对应的适配组件已构建时）也统一放在
  `build/example/Release/`，可运行
  `ctest --test-dir build -C Release`

### 运行

```bash
# 演示程序：初始化连接池 -> 执行查询 -> 归还 -> 关闭
build/example/Release/dbpool_demo.exe 127.0.0.1 3306 root 123456 test
build/example/Release/dbpool_demo.exe --help

# 也可以用环境变量提供连接参数
set MYSQL_HOST=127.0.0.1
set MYSQL_USER=root
set MYSQL_PASSWORD=123456
set MYSQL_DB=test
build/example/Release/dbpool_demo.exe
```

---

## 📦 dbpool 组件用法

### 方式一：CMake 安装后 `find_package`（核心 + 适配组件）

```bash
cmake --install build --config Release --prefix D:/sdk/dbpool
```

安装后是 1 + n 个 CMake 组件（位于 `lib/cmake/<组件名>/`）：

| 组件名 | CMake 目标 | 内容 | 额外依赖 |
| ------ | ---------- | ---- | -------- |
| `dbpool` | `dbpool::core` | 通用连接池 / `Connection` / `ConnectionConfig` / `QueryResult` / `QueryTable` / `DbPoolConfig` / `DbPoolResult` / `DbPoolBackupConfig` / `DbPoolBackupStatus` / `DbPoolBackupSource` / `DbPoolBackupSourceType` / `DbPoolBackupBase` / `DbPoolCacheConfig` | 仅 Utils、Threads |
| `dbpool-mysql` | `dbpool::mysql` | MySQL 单连接与备份组件实现 | MySQL 客户端（备份运行时另需 mysqldump） |
| `dbpool-sqlite` | `dbpool::sqlite` | SQLite 单连接与备份组件实现 | sqlite3 |
| `dbpool-postgresql` | `dbpool::postgresql` | PostgreSQL 单连接与备份组件实现 | libpq（备份运行时另需 pg_dump） |
| `dbpool-sqlserver` | `dbpool::sqlserver` | SQL Server ODBC 单连接 | ODBC |

```cmake
# 只使用通用连接池（不引入任何数据库客户端）
find_package(dbpool CONFIG REQUIRED)
target_link_libraries(app PRIVATE dbpool::core)

# 只用 MySQL：适配组件会传递依赖 dbpool::core 和 MySQL 客户端
find_package(dbpool-mysql CONFIG REQUIRED)
target_link_libraries(app PRIVATE dbpool::mysql)

# 按需加其他适配组件，例如 SQLite：
# find_package(dbpool-sqlite CONFIG REQUIRED)
# target_link_libraries(app PRIVATE dbpool::sqlite)
```

> 只构建/安装需要的适配组件时，在配置阶段关闭其他 `DBPOOL_BUILD_<库>` 选项即可；
> 未构建的适配组件不会安装其配置与库。
> 安装前缀之外还需要让 CMake 找到 `jyoushitou-utils`（例如使用 vcpkg toolchain，或把 vcpkg 的
> `installed/<triplet>` 加入 `CMAKE_PREFIX_PATH`）；各适配组件所需的数据库客户端也由对应组件配置自动查找。

### 方式二：vcpkg 覆盖端口

```bash
vcpkg install "jyoushitou-dbpool[mysql]:x64-windows" --overlay-ports=<本仓库>/ports --overlay-ports=<Utils仓库>/ports
```

> vcpkg 强制端口名小写，因此端口名是 `jyoushitou-dbpool`；CMake 组件名仍为 `dbpool` / `dbpool-mysql` 等。
> `jyoushitou-dbpool` 基础端口只安装核心连接池，不拉取任何数据库客户端；数据库适配通过 features 选择：
> `mysql` / `sqlite` / `postgresql` / `sqlserver`（可组合，如 `jyoushitou-dbpool[mysql,sqlite]`）。
> 清单模式可写 `"dependencies": [{ "name": "jyoushitou-dbpool", "features": ["mysql"] }]`。
> 安装后分别 `find_package(dbpool CONFIG REQUIRED)` 与 `find_package(dbpool-mysql CONFIG REQUIRED)`
> 即可使用 `dbpool::core` 与 `dbpool::mysql`；其他适配组件同理（`dbpool-sqlite` 等）。

### 单连接用法

以下示例按实际使用的数据库引入对应适配组件头文件，并在 CMake 中链接对应适配组件目标。

```cpp
#include "SQLite_Connection.h"
#include "PostgreSQL_Connection.h"
#include "MySQL_Connection.h"

// SQLite 单连接
Sql::SQLite::Config sqliteConfig;
sqliteConfig.path = "app.db";
Sql::SQLite::Connection sqlite(true);
if (sqlite.Connect(sqliteConfig))
{
    sqlite.QueryNoReturn("CREATE TABLE IF NOT EXISTS t (id INTEGER PRIMARY KEY, name TEXT);");
    Sql::QueryResult result = sqlite.Query("SELECT id, name FROM t;");
    if (result.ok)
    {
        // result.data.table.columns[i] 是列名，result.data.table.formats[i] 是数据类型枚举，
        // result.data.table.constraints[i] 是列约束，result.data.rows[r][i] 是第 r 行数据
    }
    sqlite.DisConnect();
}

// PostgreSQL 单连接：libpq 找不到时该封装不会参与编译，需要先安装 libpq
Sql::PostgreSQL::Config pgConfig;
pgConfig.host = "127.0.0.1";
pgConfig.port = 5432;
pgConfig.user = "postgres";
pgConfig.password = "secret";
pgConfig.database = "app";
Sql::PostgreSQL::Connection pg(true);
if (pg.Connect(pgConfig))
{
    Sql::QueryResult result = pg.Query("SELECT 1;");
    pg.DisConnect();
}

// MySQL 单连接
Sql::MySQL::Config mysqlConfig;
mysqlConfig.host = "127.0.0.1";
mysqlConfig.user = "root";
mysqlConfig.password = "secret";
mysqlConfig.database = "test";
Sql::MySQL::Connection mysql(true);
if (mysql.Connect(mysqlConfig))
{
    Sql::QueryResult result = mysql.Query("SELECT 1;");
    mysql.DisConnect();
}

// SQL Server 单连接（ODBC C API）；driver 默认 ODBC Driver 18 for SQL Server
Sql::SQLServer::Config sqlServerConfig;
sqlServerConfig.host = "127.0.0.1";
sqlServerConfig.port = 1433;
sqlServerConfig.database = "master";
sqlServerConfig.trustedConnection = true;   // Windows 集成认证
sqlServerConfig.encrypt = false;
Sql::SQLServer::Connection sqlServer(true);
if (sqlServer.Connect(sqlServerConfig))
{
    Sql::QueryResult result = sqlServer.Query("SELECT 1 AS one;");
    sqlServer.DisConnect();
}
```

公共类型按职责拆分在以下头文件中：

- `Common.h`：`DbResult`、`DbType`、`QueryStatus`、`QueryPage`、`DbValue`、`DbFieldValue`、`DbCompareOp` 与
  `DbCondition`。
- `QueryTable.h`：`QueryDefaultValueType`、`QueryDefaultValue`、`QueryColumnConstraint`、`QueryTable` 与
  `QueryTableMap`。
- `QueryResult.h`：`QueryRow`、`QueryData` 与 `QueryResult`。
- `DbPoolBackup.h`：`DbPoolBackupConfig`、`DbPoolBackupStatus`、`DbPoolBackupSourceType`、`DbPoolBackupSource`
- `DbPoolSnapshot.h`：`DbPoolSnapshotDriver`、快照表/列/对象结构；由 `DbPool` 统一管理注册
  与备份组件基类 `DbPoolBackupBase`。
- `DbPoolCache.h`：统一缓存与热点表统计配置 `DbPoolCacheConfig`。
- `DbPoolConfig.h`：`ConnectionConfig`、`DbPoolConfig` 与 `DbPoolResult`。
- `Connection.h`：通用连接基类 `Connection`。

`QueryResult` 包含 `ok`（是否成功）、`status`（`Sql::QueryStatus` 状态码）、`error`（失败原因）、
`info`（附加信息，可能为空）和 `data`（`QueryData` 查询数据）。查询接口填充结果时始终保证
`ok == (status == Sql::QueryStatus::Success)`：执行成功（包括空结果集和无结果集语句）时 `status` 为 `Success`，
数据库执行失败时为 `Failed`，裸 SQL 开关禁用时为 `Disabled`，未连接时为 `NotConnected`，
标识符、条件或分页参数校验失败时为 `InvalidParam`。`Sql::QueryStatus` 与 `Sql::DbResult` 均定义在
`Common/include/Common.h`；DML / DDL 接口仍使用 `Sql::DbResult`。
`QueryData` 包含 `table`（`QueryTable`）和 `rows`（二维数据行，单元格类型为
`std::optional<std::string>`，SQL NULL 对应 `std::nullopt`）。`QueryTable` 包含 `name`（表名）、`columns`（列名数组）、
`formats`（按列顺序保存 `Sql::DbType`
数据类型枚举的数组；枚举定义在 `Common/include/Common.h`，如 `Int32`、`String`、`DateTime`、`Json` 等）
和 `constraints`（与 `columns` 按顺序对应的 `QueryColumnConstraint` 数组）。`QueryColumnConstraint` 包含
`nullable`、`primaryKey`、`unique`、`autoIncrement`、`unsignedType`、`maxLength`、`decimals` 与
`QueryDefaultValue defaultValue`（包含 `hasDefault`，以及 `QueryDefaultValueType value`，可保存 NULL、布尔、
有符号/无符号整数、浮点或字符串），供后续连接类做值校验。
有结果集但返回 0 行时 `data.table.columns`、`data.table.formats` 与
`data.table.constraints` 保留列元数据、`data.rows` 为空；无结果集的语句 `data.table` 的三个数组与 `data.rows` 均为空。
`data.table.formats` 由各后端驱动元数据映射生成：SQLite 优先使用声明类型，表达式列使用首行运行时类型；
PostgreSQL 按内置类型 OID 映射；无法识别的类型统一归为 `DbType::Other`，SQLite 未声明类型且没有数据行的
表达式列保持 `DbType::Unknown`。`data.table.constraints` 也尽可能由驱动元数据填充：MySQL 使用字段 flags、
length、decimals 与 default，SQLite 使用 `sqlite3_table_column_metadata` 的非空、主键与自增信息，
SQL Server 使用 `SQLDescribeCol` 的可空、长度与小数位；未获取到的约束保持默认值。
`info` 保存语句的附加信息，可能为空：MySQL 适配组件填入
`mysql_info()` 返回的内容，PostgreSQL 适配组件填入 `PQcmdStatus()` 返回的命令状态；其余情况保持为空字符串。
SQLite 的 `:memory:` 数据库只存在于当前连接实例中。

`Sql::Connection` 提供公共虚接口 `Close()`（`noexcept`），用于主动关闭并失效当前连接、释放底层数据库句柄；
该接口可重复调用，不销毁 `Connection` 对象本身。它也是连接池销毁时关闭仍被借出连接的统一入口。

`Sql::Connection` 的受保护接口 `ValidateValue(value, type, constraint, error)` 按 `DbType` 与
`QueryColumnConstraint` 校验 NULL、整数范围、无符号、布尔、浮点/定点格式、长度等约束；
`QueryTableStructure(table)` 默认通过空结果集查询读取表结构与列约束，各后端可以覆盖；
`QueryTableNames(names)` 由各后端实现，用于列出当前数据库中的用户基础表。`Insert`、`Update` 与 `DeleteWhere`
会自动使用表结构调用这些校验，具体规则见下文 DML 接口说明。

`Sql::Connection` 内部持有 `Sql::QueryTableMap tableStructures`
（即 `std::unordered_map<std::string, QueryTable>`）。各后端连接成功后会自动查询当前数据库中的用户基础表并加载表结构，
断开连接时清空；可通过 `GetTableStructures()` 按表名读取，`RefreshTableStructures()` 手动刷新。
上层连接池或调用方也可以通过 `SetTableStructures(map)` 替换当前缓存，映射的 key 会同步写入对应
`QueryTable::name`。`ExecuteDDL` 成功后会再次刷新该映射；直接通过 `QueryNoReturn` 执行 DDL 后需手动调用
`RefreshTableStructures()` 同步。使用表结构校验的 DML 接口同样依赖这份缓存，原始 DDL 后应先刷新再执行 DML。

`Sql::Connection` 还提供通用查询辅助接口 `Select(columns, tables)`、`Select(columns, table)`、
`SelectSafe(columns, table)`、`SelectWhere(columns, tables, where)`、`SelectWhere(columns, tables, conditions)`、
`SelectLike(columns, tables, where, value)` 与 `SelectLike(columns, tables, condition)`，均返回 `Sql::QueryResult`。
`Select(columns, table)` 接收列名 vector，`SelectSafe` 接收逗号分隔的简单列名，两者都只允许单个简单表名并逐项校验；
带 `DbCondition` 的重载会校验表名、列名和条件运算符，并由适配组件转义条件值；原始 `where`、`value` 以及原始
`Select` 的 `columns`、`tables` 会直接拼接到 SQL，外部输入需先自行校验。MySQL 适配组件在底层 `QueryImpl()` 中
使用 `mysql_real_query` 原生执行路径，并在结果转换时按行数预留容量；查询辅助接口复用基类统一实现。

所有 `Select*` 查询辅助接口都支持可选的 `QueryPage{page, pageSize}` 分页参数，默认 `page=1`、`pageSize=0` 表示不分页；
`pageSize>0` 时自动追加后端分页 SQL（SQL Server 使用 `OFFSET/FETCH`，其余使用 `LIMIT/OFFSET`）。
`SetForcePaginationEnabled(true)` 开启强制分页后，未提供 `pageSize>0` 的 `QueryPage` 查询会直接返回
`ok=false`、`status=Sql::QueryStatus::InvalidParam` 及错误原因；该开关只作用于 `Select*` 查询辅助接口，不影响 `Query`、
`QueryNoReturn` 和内部表结构查询。
接收原始 SQL 片段的 `Select`、`SelectWhere(columns, tables, where)` 与 `SelectLike(columns, tables, where, value)`
还会经过 `SetRawQueryEnabled` 开关检查；列向量 `Select`、`SelectSafe` 及带 `DbCondition` 的重载不受该开关限制。

`Sql::Connection` 的 DML 辅助接口统一返回 `Sql::DbResult`：

- `Insert(table, fields)`
- `Update(table, fields, conditions)`
- `Delete(table)`
- `DeleteWhere(table, conditions)`

其中 `fields` 是 `DbFieldValue` 列表（列名 + `std::optional<std::string>` 值，`std::nullopt` 表示 NULL）；
`conditions` 是 `DbCondition` 列表（列名、`DbCompareOp` 与值，多个条件按 AND 组合；支持 `= / <> / < / <= / > / >= / LIKE`）。
表名和列名会按简单标识符规则校验（字母/数字/下划线，可带点号分隔的 schema），值由各数据库适配组件按自身语法
转义为 SQL 字面量，避免通过值注入 SQL。参数非法返回 `InvalidParam`；需要函数、OR 条件或复杂 SQL 表达式时
使用 `QueryNoReturn`，由调用方保证 SQL 可信。

在标识符与条件语法校验通过后、真正执行 SQL 前，`Insert`、`Update` 和 `DeleteWhere` 还会使用 `tableStructures`
按列名精确匹配校验参数。缓存中没有该表或该表的 `columns` 为空时，会先调用 `QueryTableStructure()` 按需加载并写入缓存。
校验规则如下：

- `Insert` / `Update` 的字段列以及 `Update` / `DeleteWhere` 的条件列必须存在于表结构。
- 非 NULL 的字段值和条件值按对应列的 `DbType` 与 `QueryColumnConstraint` 校验类型、整数范围、无符号、长度、
  小数位等约束；表结构缺少对应类型或约束时，分别回退为 `DbType::Unknown` 和默认约束。
- 条件值为 `NULL` 时跳过类型与可空约束校验，以继续支持 `IS NULL` / `IS NOT NULL`（仍需通过条件运算符检查）。
- 表结构校验失败会记录包含列名和原因的错误并返回 `InvalidParam`，不执行 SQL；表结构无法获取时跳过该项校验，
  保持兼容，由数据库自身约束兜底。

DDL 表操作提供 `Create(table, definition)`、`Alter(table, action)`、`Drop(table)`，
其他完整 DDL 语句可通过 `ExecuteDDL(sql)` 执行。这些接口默认启用，可用 `SetDDLEnabled(false)` 禁用、
`IsDDLEnabled()` 查询状态；这些接口返回 `Sql::DbResult`，其中 DDL 被禁用时返回 `Disabled`，
未连接返回 `NotConnected`，执行失败返回 `Failed`，成功返回 `Success`，参数非法返回 `InvalidParam`。
表名会做标识符校验；`definition` 和 `action` 会先经过 `ValidateDDLFragment()` 安全检查，禁止 NUL、分号、
`--` / `/* */` 注释和未闭合的引号/括号。`ExecuteDDL(sql)` 只允许单条语句，可带一个结尾分号，且不允许 SQL 注释。
这些方法和 `ExecuteDDL()` 仍执行调用方提供的 DDL 语义，片段必须来自可信代码；`QueryNoReturn` 不受 DDL 开关和
这些安全检查限制。

MySQL 适配组件复用基类的通用 DDL 校验和 SQL 拼装逻辑，底层执行仍通过 MySQL 原生 `QueryNoReturn()` 的
`mysql_real_query` 路径。基类通用示例：

```cpp
conn.Create("users", "id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY, name VARCHAR(64) NOT NULL");
// create table users (...)；

conn.Alter("users", "ADD COLUMN age INT NULL");
// alter table users ADD COLUMN age INT NULL；

conn.Drop("users");
// drop table users；
```

MySQL 适配组件还提供两个专属 DDL 接口：

- `Create(table, definition, tableOptions)`：创建表并追加 MySQL 表级选项。
- `CreateAs(table, selectSql, tableOptions = "")`：通过 SELECT 结果创建表（`CREATE TABLE ... AS SELECT`）。

```cpp
conn.Create("users",
            "id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY, name VARCHAR(64) NOT NULL",
            "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

conn.CreateAs("users_backup", "SELECT * FROM users", "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");
// create table users_backup ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 as SELECT * FROM users;
```

这两个接口仍调用基类 `ExecuteDDL()`，因此受 `SetDDLEnabled()` 开关控制，并保持相同的返回码与表结构刷新行为。
`definition` 和 `tableOptions` 会经过 `ValidateDDLFragment()`，`selectSql` 会经过 `ValidateSelectSql()`（必须为单条
`SELECT` / `WITH` 查询）。它们仍按调用方内容拼接到 SQL，必须来自可信代码，且片段无需以分号结尾。
`Alter(table, action)` 的 `action` 已经可以传入 MySQL 专属子句（如 `ENGINE=InnoDB`）；更复杂的完整 DDL 仍可使用
`ExecuteDDL(sql)`。

SQLite 适配组件同样提供两个单连接 DDL 扩展：

- `Create(table, definition, tableOptions)`：创建表并追加 SQLite 表级选项。
- `CreateAs(table, selectSql)`：通过 SELECT 结果创建表（`CREATE TABLE ... AS SELECT`）。

```cpp
conn.Create("users",
            "id INTEGER PRIMARY KEY, name TEXT NOT NULL",
            "STRICT, WITHOUT ROWID");

conn.CreateAs("users_backup", "SELECT id, name FROM users");
// create table users_backup as SELECT id, name FROM users;
```

`tableOptions` 可使用 SQLite 的 `STRICT`、`WITHOUT ROWID` 等表级选项，多个选项用逗号分隔；SQLite 的
`CREATE TABLE ... AS SELECT` 不支持表级选项，因此 `CreateAs` 不接收 `tableOptions`。这两个接口复用基类的安全校验和
`ExecuteDDL()` 执行流程，受 `SetDDLEnabled()` 控制，并保持相同的返回码与表结构刷新行为。

PostgreSQL 适配组件同样提供 `Create(table, definition, tableOptions)` 与
`CreateAs(table, selectSql, tableOptions = "")`：

```cpp
conn.Create("users", "id BIGINT PRIMARY KEY, name VARCHAR(64)",
            "WITH (fillfactor=70) TABLESPACE fastspace");

conn.CreateAs("users_backup", "SELECT * FROM users", "TABLESPACE fastspace");
// create table users_backup TABLESPACE fastspace as SELECT * FROM users;
```

`tableOptions` 可使用 PostgreSQL 的 `USING`、`WITH (...)`、`TABLESPACE ...` 等表级选项；CTAS 的
`WITH [NO] DATA` 等完整语法可通过 `ExecuteDDL(sql)` 执行。上述接口同样受 DDL 开关控制，并保持相同的参数校验、
返回码和表结构刷新行为。

PostgreSQL 表名支持 schema 限定形式，如 `analytics.users`。schema 级 DDL 提供：

- `CreateSchema(schema, options = "")`：`options` 只允许空或 `AUTHORIZATION <role>`。
- `AlterSchema(schema, action)`：只允许 `RENAME TO <new_name>` 或 `OWNER TO <role>`。
- `DropSchema(schema, cascade = false)`：`cascade=true` 时追加 `CASCADE`。

```cpp
conn.CreateSchema("analytics", "AUTHORIZATION myrole");
conn.Create("analytics.users", "id BIGINT PRIMARY KEY", "WITH (fillfactor=70)");
conn.AlterSchema("analytics", "OWNER TO data_owner");
conn.DropSchema("analytics", true);
```

其中 `<role>` 可以是简单标识符或 `CURRENT_ROLE` / `CURRENT_USER` / `SESSION_USER`。这些接口同样受 DDL 开关控制，
并保持相同的返回码和表结构刷新行为。`IF NOT EXISTS`、内嵌 schema_element 等完整语法可通过 `ExecuteDDL()` 执行
（同样遵循单条语句和禁止 SQL 注释的检查）。

SQL Server 适配组件提供 `Create(table, definition, tableOptions)` 和
`CreateAs(table, selectSql, tableOptions = "")`：

```cpp
conn.Create("dbo.users", "id INT PRIMARY KEY, name NVARCHAR(64) NOT NULL", "ON [PRIMARY]");

conn.CreateAs("dbo.users_backup", "SELECT id, name FROM dbo.users", "ON [PRIMARY]");
// select * into dbo.users_backup ON [PRIMARY]
// from (SELECT id, name FROM dbo.users) as [__dbpool_ctas];
```

`Create` 的 `tableOptions` 可追加 `ON <filegroup>`、`TEXTIMAGE_ON <filegroup>`、`FILESTREAM_ON <filegroup>`、
`WITH (...)` 等 SQL Server 表级选项。SQL Server 没有 `CREATE TABLE ... AS SELECT` 语法，`CreateAs` 使用
`SELECT ... INTO` 实现；其 `tableOptions` 仅支持 `SELECT ... INTO` 的目标表选项，如 `ON <filegroup>`。
`selectSql` 会被包装为派生表，因此须为可嵌入派生表的单条 `SELECT` 查询，不支持前导 `WITH`，普通 `ORDER BY`
也需配合 `TOP` / `OFFSET` 等条件；更复杂的 `SELECT ... INTO` 可直接使用 `ExecuteDDL(sql)`。

这两个接口会分别对 `definition`、`tableOptions` 和 `selectSql` 做 DDL 片段或 SELECT 安全检查，复用
`ExecuteDDL()` 的开关、返回码和表结构刷新行为；拼接片段必须来自可信代码。

DDL 安全检查方法也可单独调用：

- `Sql::Connection::ValidateDDLFragment(fragment, allowEmpty = false)`：检查列定义、表选项、ALTER 动作等片段。
- `Sql::Connection::ValidateSelectSql(sql)`：检查 CTAS 是否为单条 `SELECT` / `WITH` 查询。
- `Sql::Connection::ValidateDDLStatement(sql)`：检查完整 DDL 是否为单条语句（允许一个结尾分号）。
- `Sql::PostgreSQL::Connection::ValidateSchemaName()`、`ValidateSchemaOptions()`、`ValidateSchemaAction()`：
  PostgreSQL schema 名、`AUTHORIZATION` 选项以及 `RENAME TO` / `OWNER TO` 动作的白名单校验。

`Query(sql)` 默认允许直接执行裸 SQL，可用 `SetRawQueryEnabled(false)` 禁用、`IsRawQueryEnabled()` 查询状态；
禁用时会返回 `ok=false`、`status=Sql::QueryStatus::Disabled` 且不执行 SQL。该开关作用于 `Query()` 以及接收原始
SQL 片段的 `Select`、
`SelectWhere(columns, tables, where)` 与 `SelectLike(columns, tables, where, value)`；不影响 `QueryNoReturn`、
列向量 `Select`、`SelectSafe`、带 `DbCondition` 的 `SelectWhere` / `SelectLike`、DML / DDL 辅助接口以及各适配组件
自有的原生查询接口。

### 通用连接池用法

`Sql::DbPool` 不绑定具体数据库，并采用懒汉单例模式：首次调用 `Instance()` 时创建全进程唯一的连接池实例，
不能自行构造或拷贝。通过 `init<TConnection>(poolConfig, connectionConfig)` 指定连接类型和连接配置即可接入
任意适配组件的连接，下面以 MySQL 为例
（其他适配组件同理，只需替换连接类型和配置）：

```cpp
#include "DbPool.h"
#include "MySQL_Connection.h"

#include <memory>
#include <utility>

Sql::MySQL::Config connectionConfig;
connectionConfig.host = "127.0.0.1";
connectionConfig.user = "root";
connectionConfig.password = "secret";
connectionConfig.database = "test";

Sql::DbPoolConfig poolConfig;
poolConfig.initSize = 2;
poolConfig.maxSize = 8;
poolConfig.idleTimeoutSeconds = 60;
poolConfig.waitQueueMax = 100;

Sql::DbPool& pool = Sql::DbPool::Instance();
if (pool.init<Sql::MySQL::Connection>(poolConfig, connectionConfig) == Sql::DbPoolResult::Success)
{
    std::shared_ptr<Sql::Connection> conn = pool.GetConnection();
    if (conn != nullptr)
    {
        Sql::QueryResult result = conn->Query("SELECT 1;");
        pool.ReConnection(std::move(conn));
    }
    pool.shutdown();
}
```

`init<TConnection>()` 要求 `TConnection` 继承 `Sql::Connection`、支持 `Connection(bool)` 构造，并提供
`bool Connect(const TConfig&)`；调用处需要包含对应适配组件的头文件。连接池内部通过
`std::make_shared<TConnection>(tempConnect)` 创建连接并调用 `Connect(connectionConfig)`，同时保存
连接池配置与完整连接配置的副本：`DbPoolConfig` 直接作为池成员保存，后端 `TConfig` 使用 `std::any` 类型擦除保存，
保留 MySQL / PostgreSQL / SQL Server 的派生配置字段以及 SQLite 的路径配置；后续临时扩容和 Ping 失败重建均使用
这份已保存的配置副本。

`init`、`ReConnection`、`WaitForConnection` 和 `shutdown` 返回 `Sql::DbPoolResult`：

- `Success`：操作成功。
- `Failed`：连接创建、初始化或重建失败。
- `InvalidParam`：参数非法。
- `AlreadyInitialized`：连接池已经初始化，需先调用 `shutdown()`。
- `NotInitialized`：连接池未初始化或已经关闭。
- `WaitQueueFull`：等待队列已满。
- `ClosedWithBorrowed`：`shutdown()` 已完成，但关闭时仍有调用方持有借出连接。
- `NotLeased`：归还的连接不在当前借出记录中。
- `Rebuilt`：归还时 Ping 失败，已重建替代连接。

`GetConnection()` 仍返回 `shared_ptr<Connection>`，`WaitQueueSize()` 返回队列长度。

连接池对连接的所有权分为两种情况：

- 空闲连接保存在池内，由池通过 `shared_ptr` 强持有，可用于复用。
- `GetConnection()` 将空闲连接移出空闲队列并返回 `shared_ptr`；借出期间池只在 `leasedConnections_` 中保存
  `weak_ptr`，不会通过强引用延长连接生命周期。调用方应持有返回的 `shared_ptr` 直到用完，并通过
  `ReConnection(std::move(conn))` 归还。
- `ReConnection()` 无等待者时将连接重新放入空闲队列，恢复池的强持有；有等待者时会把 `shared_ptr` 直接交给
  `WaitCallback`，池仍只保留 `weak_ptr` 跟踪。`WaitForConnection` 的回调类型为
  `std::function<void(std::shared_ptr<Connection>)>`。
- 如果调用方未归还就释放了唯一的 `shared_ptr`，连接会销毁；池在后续获取连接时清理这条失效的 `weak_ptr` 记录
  并释放容量。正常使用仍应显式调用 `ReConnection()`。

连接池监控线程通过 `GetIdleSeconds()` 读取 `LastUsedTime` 判断空闲超时。四个单连接组件会在 `Connect()`、
`Ping()` 成功以及 `Query()` / `QueryNoReturn()` 成功时调用 `SetUpdateLastTime()`；连接归还到空闲队列时池也会
再次刷新该时间。`SetUpdateLastTime()` 是 `Connection` 的 protected 接口，连接池通过友元关系在归还空闲连接时刷新；
外部统一通过公开的 `GetIdleSeconds()` 读取连接空闲秒数。

`shutdown()` 和连接池析构都会调用 `Close()` 关闭空闲连接，以及仍能锁定成功的借出连接，再释放空闲队列和弱引用记录。
借出连接的对象内存仍由调用方持有的 `shared_ptr` 管理，最后一个 `shared_ptr` 释放后才真正销毁；关闭后连接立即失效，
不能继续使用。`shutdown()` 返回 `ClosedWithBorrowed` 只表示关闭时仍有调用方持有借出连接，并不表示连接仍在运行；释放持有的
`shared_ptr` 后可再次调用 `shutdown()`。关闭过程中不得有其他线程同时访问这些连接；关闭后必须重新 `init` 才能再次借出。

连接对象提供向下转换模板 `AsShared<T>()`，用于从 `Sql::Connection` 取得具体后端的 `shared_ptr`：

```cpp
std::shared_ptr<Sql::Connection> leased = pool.GetConnection();
if (leased != nullptr)
{
    std::shared_ptr<Sql::MySQL::Connection> conn = leased->AsShared<Sql::MySQL::Connection>();
    if (conn != nullptr)
    {
        conn->CreateAs("users_backup", "SELECT * FROM users");
    }
    conn.reset();
    pool.ReConnection(std::move(leased));
}
```

`AsShared<T>()` 通过 `dynamic_cast` 做运行时类型检查，目标类型不匹配时返回空指针。返回的 `shared_ptr` 与当前借出的
`shared_ptr` 共享同一个所有权控制块，会延长连接对象生命周期；如果当前对象不是由 `shared_ptr` 管理，同样返回空指针。
它不会自动归还连接：调用方应在归还前释放自己的所有 `shared_ptr` 副本，再调用 `ReConnection()`。归还后连接可能被
连接池重新借出，因此不得继续通过任何旧副本访问连接。

### 快速查询接口

`DbPool` 提供两个简单入口，用于一次性执行 SQL 而无需手动获取和归还连接：

```cpp
bool hit = false;
Sql::QueryResult result = pool.Query("SELECT id, name FROM users WHERE id = 1;", &hit);
if (result.ok)
{
    // 首次 hit=false；相同 SQL 再查询时会命中缓存
}

if (!pool.QueryNoReturn("UPDATE users SET name = 'new' WHERE id = 1;"))
{
    // 执行失败或当前没有可用连接
}
```

- `Query(sql, cacheHit)`：先按 SQL 文本查连接池统一缓存；命中时直接返回，不获取连接。未命中时自动借出连接并调用
  `Connection::Query(sql)`，返回 `QueryResult`，结束后自动归还连接。只有以 `SELECT` 开头的成功结果会写入缓存
  （所有条目共享 `maxCachedRows` 行容量和 LRU，空结果条目按 1 行计，单个结果集超过容量时不缓存）；结果集按行保存，
  每个行项在最后一次使用后 `cacheTtlSeconds` 秒过期（默认 24 小时），同一 SQL 仅当整组行均未过期时命中，
  命中时刷新整组行时间。`cacheHit` 可传空。
- `QueryNoReturn(sql)`：自动借出连接并调用 `Connection::QueryNoReturn(sql)`，返回是否执行成功；结束后自动归还连接。
  成功后清空统一缓存；成功的数据写入会在识别到目标表时计入修改频率。适合执行 DML/DDL；
  也可以继续手动借出连接执行 SQL。
- 通过 `GetConnection()` 借出的 `Connection` 执行成功的 `SELECT`（包括 `Query` 和各 `Select*` 辅助接口）也会写入
  同一份统一缓存；成功执行非 `SELECT` 的 `Query`、`QueryNoReturn` 及 DML/DDL 会清空缓存，成功的数据写入
  会计入修改频率。
- 无法借出连接（未初始化、已关闭或当前没有空闲连接）且查询未命中缓存时，`Query()` 返回 `status=NotConnected` 且
  `error` 给出原因，`QueryNoReturn()` 返回 `false`；不会进入等待队列。
- 连接上的裸 SQL 开关等设置会影响本次执行；两个接口不再绕过修改频率统计，成功写入且能识别目标表时会更新修改频率，
  `SELECT` 不计入。`Query()` 使用按 SQL 文本的统一缓存；缓存 DML、`QueryNoReturn()`、`InvalidateCachedTable()` 和
  `ClearCache()` 都会清空统一缓存。独立创建的 `Connection` 不参与连接池缓存，外部直接改库后仍需调用
  `InvalidateCachedTable()` 或 `ClearCache()`。

### 通用备份接口（默认关闭，文件备份 + 独立数据库快照）

DbPool 提供与数据库无关的备份配置、状态、定时调度和启停管理，实际备份由继承 `Sql::DbPoolBackupBase` 的备份组件实现。
Common 中的基类统一实现目录创建、时间戳命名、失败清理和保留策略；SQLite 适配组件中的 `SQLiteBackupComponent`
通过 SQLite 原生在线备份 API 复制文件数据库，MySQL 适配组件中的 `MySQLBackupComponent` 调用 `mysqldump`、
PostgreSQL 适配组件中的 `PostgreSQLBackupComponent` 调用 `pg_dump` 导出 SQL 备份，SQL Server 适配组件中的
`SQLServerBackupComponent` 生成可执行的 T-SQL 逻辑备份脚本；四个组件同时提供数据库快照驱动。
其他适配组件或业务层可以通过继承基类并通过 `SetBackupComponent()` 替换当前备份组件。

备份默认关闭：`DbPoolConfig::backup.enabled` 默认为 `false`，`init` 成功后不会自动启动；
可将 `enabled` 设为 `true` 让 `init` 自动启动，也可以随时显式调用 `StartBackup()`。

```cpp
#include "DbPool.h"
#include "SQLite_Connection.h"

Sql::SQLite::Config sqliteConfig;
sqliteConfig.path = "D:/data/app.db";

Sql::DbPoolConfig poolConfig;
poolConfig.backup.enabled = true;              // 默认 false；设为 true 时 init 成功后自动启动
poolConfig.backup.backupDirectory = "D:/data/backups";
poolConfig.backup.intervalSeconds = 3600;      // 启动后立即备份一次，之后每 3600 秒备份一次
poolConfig.backup.maxBackups = 24;             // 0 表示不清理；具体含义由备份组件解释

Sql::DbPool& pool = Sql::DbPool::Instance();
if (pool.init<Sql::SQLite::Connection>(poolConfig, sqliteConfig) == Sql::DbPoolResult::Success)
{
    // 显式启动（此时忽略 config.enabled）：
    // pool.StartBackup(poolConfig.backup);

    const Sql::DbPoolBackupStatus status = pool.GetBackupStatus();
    // status.running / status.component / status.lastSucceeded
    // status.lastError / status.lastBackupOutput
    // status.lastFileOutput / status.lastDatabaseOutput / status.lastWarnings
}

pool.StopBackup(); // 停止后台任务，并等待当前备份完成
pool.shutdown();   // shutdown() 也会自动停止备份任务
```

备份管理接口：

- `StartBackup(config)`：启动后台备份任务；启动后立即调用备份组件执行一次，之后按 `intervalSeconds` 周期执行。
  返回 `Success`、`InvalidParam`（间隔为 0、数据库快照缺少目标类型/目标连接，或当前连接池无法由已注册组件处理）、`AlreadyInitialized`
  （任务已在运行）、`NotInitialized`（连接池未初始化或已关闭）或 `Failed`（备份线程创建失败）。
- `StopBackup()`：停止后台任务并等待正在执行的备份完成；未运行时也返回 `Success`，可重复调用。
- `IsBackupRunning()`：查询备份任务是否在运行。
- `GetBackupStatus()`：返回状态快照，包含是否运行、组件名、最近一次备份是否成功、失败原因、兼容主输出
  `lastBackupOutput`、`lastFileOutput`、`lastDatabaseOutput` 和跨引擎跳过对象等 `lastWarnings`。
- `SetBackupComponent(component)`：设置或替换备份组件；传入空指针表示清除。适配组件加载时会自动注册；
  业务层可在 `init` 之后注入自定义实现。替换不会中断正在执行的任务，新组件在下次 `StartBackup()` 时生效。

备份组件基类（`Common/include/DbPoolBackup.h`）：

- `Name()`：返回构造时传入的组件名称，用于状态和日志。
- `ResolveSource(connectionConfig, source, error)`：纯虚函数，由派生类从连接池保存的后端连接配置解析
  `DbPoolBackupSource`。`source.type` 为 `DbPoolBackupSourceType::File`（文件型，`identifier` 为源文件路径）或
  `Database`（数据库型，`identifier` 为用于备份命名的源标识），`source.connectionConfig` 保存后端配置快照。
- `Backup(source, config, report, error)`：基类已实现并声明为 `final`，按 `config.mode` 执行文件备份、数据库快照或两者；
  两者同时执行时某一形式失败不会抹掉另一形式已成功的输出，`report` 保留成功结果和告警。
- 兼容接口 `Backup(source, config, output, error)` 仍可用，成功时文件输出优先，否则返回数据库快照输出。
- 文件备份负责创建备份目录、生成带本地时间戳的唯一文件名、调用 `BackupToFile()`、失败清理和按 `maxBackups`
  清理历史文件；数据库快照由 `BackupToDatabase()` 默认调用通用快照引擎，派生类可按需覆盖。
- 文件名时间戳来自 `Utils::Time::getNowtimeMs()`，并归一化为 `YYYYMMDD-HHMMSS-mmm`。
- `BackupToFile(source, destination, error)`：受保护的纯虚函数，由派生类完成实际备份文件写入。
- `BackupToDatabase(source, config, output, warnings, error)`：受保护的虚函数，默认调用独立目标数据源快照引擎。
- 周期调度、线程、状态、互斥和 `enabled` 自动启动由 DbPool 统一管理；内置组件只需实现
  `ResolveSource()` 与 `BackupToFile()`，数据库快照统一复用引擎。
- 适配组件可提供 `static void RegisterBackupComponent()` 钩子，`init<TConnection>()` 会在初始化前调用它注册备份组件；
  也可以直接调用 `DbPool::SetBackupComponent()` 注入实现。
- `SQLiteBackupComponent` 的 `BackupToFile()` 使用 `sqlite3_backup_*` 完成实际复制；
  `MySQLBackupComponent` 调用 `mysqldump`，`PostgreSQLBackupComponent` 调用 `pg_dump` 生成 SQL 备份文件。

替换组件示例（在 `init` 之后设置，避免被适配组件的自动注册覆盖；如果 `init` 时启用了自动备份，
需要先停止旧组件启动的任务）：

```cpp
pool.SetBackupComponent(std::make_shared<MyBackupComponent>());
pool.StopBackup(); // 若 init 时已自动启动旧组件，先停止旧任务
pool.StartBackup(poolConfig.backup);
```

通用行为：

- 后台备份失败不会结束任务，失败原因写入 `DbPoolBackupStatus::lastError` 并输出错误日志，后续继续按周期重试。
- `StopBackup()` 和 `shutdown()` 会等待当前正在执行的备份完成。
- 核心库不依赖任何数据库客户端或具体备份实现；备份组件由适配组件注册。
- 当前进程未加载或未注册备份组件时，`StartBackup()` 会抛出 `std::runtime_error`；若 `init` 配置
  `backup.enabled=true`，也会在自动启动备份时抛出异常并关闭本次已初始化的连接池。

SQLite 备份组件的实现行为：

- `SQLite/include/SQLite_Backup.h` 声明 `Sql::SQLite::SQLiteBackupComponent`，它继承 `DbPoolBackupBase`
  （`Name()` 为 `sqlite`）；SQLite 适配组件加载时自动注册该组件，
  `init<Sql::SQLite::Connection>()` 也会确保注册。
- 备份源是当前连接池使用的 SQLite 文件路径；`:memory:`、`SQLITE_OPEN_MEMORY` 和 `file:` URI 路径不支持备份，
  `StartBackup()` 返回 `InvalidParam`。
- `backupDirectory` 为空时使用源数据库所在目录；指定目录不存在时会自动创建。
- 每次备份生成独立文件，命名为 `<源数据库文件名>.backup-<本地时间 YYYYMMDD-HHMMSS-mmm>.bak`，例如
  `app.db.backup-20261230-080000-123.bak`。`maxBackups` 只统计并清理由 SQLite 组件生成的、同一源数据库的历史备份。

MySQL 备份组件的实现行为：

- `MySQL/include/MySQL_Backup.h` 声明 `Sql::MySQL::MySQLBackupComponent`，它继承 `DbPoolBackupBase`
  （`Name()` 为 `mysql`）；MySQL 适配组件加载时自动注册该组件，`init<Sql::MySQL::Connection>()` 也会确保注册。
- 备份源类型为 `DbPoolBackupSourceType::Database`：`ResolveSource()` 校验配置并生成携带 MySQL 配置快照的备份源，
  `identifier` 为清理后的数据库名；数据库名为空或当前连接池不是 MySQL 时，`StartBackup()` 返回 `InvalidParam`。
- `BackupToFile()` 调用 `mysqldump --single-transaction --routines --events --triggers --no-tablespaces --hex-blob`，
  通过 `--host` / `--port` / `--user` 传入连接参数，使用位置参数指定数据库，并通过 `--result-file` 写入目标文件；
  密码通过子进程环境变量 `MYSQL_PWD` 传递，不会出现在命令行参数中。
- `--single-transaction` 为 InnoDB 等事务表提供一致性快照；MyISAM 等非事务表不保证一致性。`--routines` / `--events`
  需要对应权限，权限不足时备份会失败并记录原因。
- `mysqldump` 需要位于 `PATH` 中，或通过 `MySQL::Config::mysqldumpPath` 指定可执行文件。备份文件是 SQL
  （可用 `mysql` 客户端恢复）；`backupDirectory` 为空时使用当前目录。
- 备份文件命名为 `<数据库名>.backup-<本地时间 YYYYMMDD-HHMMSS-mmm>.bak`，数据库名中不适合作为文件名的字符会替换为
  `_`。`maxBackups` 只统计并清理同一源标识的历史备份。
- `mysqldump` 启动或执行失败时，失败原因写入 `DbPoolBackupStatus::lastError`，后台任务不会退出，会按周期继续重试。
- 冒烟测试 `dbpool_mysql_backup_smoke` 默认使用可控的 fake `mysqldump`；设置 `DBPOOL_MYSQL_BACKUP_REAL_TEST=1`
  并提供 `DBPOOL_MYSQL_HOST` / `DBPOOL_MYSQL_PORT` / `DBPOOL_MYSQL_USER` / `DBPOOL_MYSQL_PASSWORD` /
  `DBPOOL_MYSQL_DATABASE` 等环境变量后，会追加一次真实 `mysqldump` 备份校验。

MySQL 备份配置示例：

```cpp
#include "MySQL_Connection.h"

Sql::MySQL::Config mysqlConfig;
mysqlConfig.host = "127.0.0.1";
mysqlConfig.port = 3306;
mysqlConfig.user = "root";
mysqlConfig.password = "secret";
mysqlConfig.database = "app";
mysqlConfig.mysqldumpPath = "mysqldump"; // 也可指定完整路径

Sql::DbPoolConfig poolConfig;
poolConfig.backup.enabled = true;
poolConfig.backup.backupDirectory = "D:/data/mysql_backups";
poolConfig.backup.intervalSeconds = 3600;
poolConfig.backup.maxBackups = 24;

Sql::DbPool& pool = Sql::DbPool::Instance();
pool.init<Sql::MySQL::Connection>(poolConfig, mysqlConfig);
```

PostgreSQL 备份组件的实现行为：

- `PostgreSQL/include/PostgreSQL_Backup.h` 声明 `Sql::PostgreSQL::PostgreSQLBackupComponent`，它继承
  `DbPoolBackupBase`（`Name()` 为 `postgresql`）；PostgreSQL 适配组件加载时自动注册该组件，
  `init<Sql::PostgreSQL::Connection>()` 也会确保注册。
- 备份源类型为 `DbPoolBackupSourceType::Database`：`ResolveSource()` 校验配置并生成携带 PostgreSQL 配置快照的
  备份源，`identifier` 为清理后的数据库名；数据库名为空或当前连接池不是 PostgreSQL 时，`StartBackup()` 返回 `InvalidParam`。
- `BackupToFile()` 调用 `pg_dump --no-password --format=plain`，从 `Config` 传入 host、port、username、database，并通过
  子进程环境变量传递 `PGPASSWORD`、`PGSSLMODE`、`PGAPPNAME` 和 `PGCONNECT_TIMEOUT`；密码不会出现在命令行参数中。
- `pg_dump` 需要位于 `PATH` 中，或通过 `PostgreSQL::Config::pgDumpPath` 指定可执行文件。备份文件是 plain SQL
  （可用 `psql -f` 恢复）；`backupDirectory` 为空时使用当前目录。
- 备份文件命名为 `<数据库名>.backup-<本地时间 YYYYMMDD-HHMMSS-mmm>.bak`，数据库名中不适合作为文件名的字符会替换为
  `_`。`maxBackups` 只统计并清理同一源标识的历史备份。
- `pg_dump` 启动或执行失败时，失败原因写入 `DbPoolBackupStatus::lastError`，后台任务不会退出，会按周期继续重试。
- 冒烟测试 `dbpool_postgresql_backup_smoke` 默认使用可控的 fake `pg_dump` 校验调用参数、保留策略和失败清理；
  设置 `DBPOOL_POSTGRES_BACKUP_REAL_TEST=1` 并提供 `PGHOST` / `PGPORT` / `PGUSER` / `PGDATABASE` 等环境变量后，
  会追加一次真实 `pg_dump` 备份校验。

PostgreSQL 备份配置示例：

```cpp
#include "PostgreSQL_Connection.h"

Sql::PostgreSQL::Config pgConfig;
pgConfig.host = "127.0.0.1";
pgConfig.port = 5432;
pgConfig.user = "postgres";
pgConfig.password = "secret";
pgConfig.database = "app";
pgConfig.pgDumpPath = "pg_dump"; // 也可指定完整路径

Sql::DbPoolConfig poolConfig;
poolConfig.backup.enabled = true;
poolConfig.backup.backupDirectory = "D:/data/pg_backups";
poolConfig.backup.intervalSeconds = 3600;
poolConfig.backup.maxBackups = 24;

Sql::DbPool& pool = Sql::DbPool::Instance();
pool.init<Sql::PostgreSQL::Connection>(poolConfig, pgConfig);
```

SQL Server 备份组件的实现行为：

- `SQLServer/include/SQLServer_Backup.h` 声明 `Sql::SQLServer::SQLServerBackupComponent`（`Name()` 为 `sqlserver`），
  `SQLServer::Connection::RegisterBackupComponent()` 同时注册该组件与快照驱动；没有 SQL Server 客户端工具依赖。
- 文件备份生成包含 schema、表、数据、主键/唯一约束、索引以及同引擎视图/触发器/函数/存储过程的 T-SQL 脚本，
  使用 `GO` 分隔模块批次，可通过 `sqlcmd` 或 SSMS 在目标数据库执行。脚本使用 `XACT_ABORT` 并在事务中执行。
- SQL Server 的 ODBC 查询、列名和结果读取已改用 UTF-16/UTF-8 转换路径，避免中文数据按系统 ANSI 代码页损坏。
- 同引擎中聚集索引按非聚集索引复制、筛选/禁用/非行存储索引跳过并告警；文件模式使用配置中的数据库或连接串连接源库。

### 数据库快照（写入独立目标数据源）

`DbPoolBackupConfig` 增加：

```cpp
enum class DbPoolBackupMode { FileOnly, DatabaseOnly, Both };

struct DbPoolBackupConfig
{
    bool enabled = false;
    std::string backupDirectory;
    unsigned int intervalSeconds = 3600;
    std::size_t maxBackups = 10;
    DbPoolBackupMode mode = DbPoolBackupMode::FileOnly; // 默认保持原有文件备份行为
    std::string targetDatabaseType;                     // sqlite / mysql / postgresql / sqlserver
    std::any targetConnectionConfig;                    // 目标适配组件的 Config 副本
};
```

示例：MySQL 连接池同时保留 SQL 文件并把完整副本快照到另一台 PostgreSQL 服务器：

```cpp
Sql::MySQL::Config mysqlConfig;
mysqlConfig.host = "10.0.0.11";
mysqlConfig.database = "app";

Sql::PostgreSQL::Config targetConfig;
targetConfig.host = "10.0.0.12";
targetConfig.port = 5432;
targetConfig.user = "backup";
targetConfig.password = "secret";
targetConfig.database = "postgres"; // PostgreSQL 管理员连接库

Sql::DbPoolConfig poolConfig;
poolConfig.backup.enabled = true;
poolConfig.backup.backupDirectory = "D:/data/mysql_files";
poolConfig.backup.mode = Sql::DbPoolBackupMode::Both;
poolConfig.backup.targetDatabaseType = "postgresql";
poolConfig.backup.targetConnectionConfig = targetConfig;
poolConfig.backup.maxBackups = 24;

Sql::DbPool& pool = Sql::DbPool::Instance();
// 目标 PostgreSQL 适配组件必须已构建、链接并加载；其快照驱动会随适配组件注册。
pool.init<Sql::MySQL::Connection>(poolConfig, mysqlConfig);
```

数据库快照行为：

- 目标适配器由 `targetDatabaseType` 指定，必须是对应适配组件已加载的小写名称；核心库不静态依赖任何数据库客户端。
- 源与目标为同一服务器/存储时，引擎拒绝执行并报错，避免源服务器故障时快照一起丢失；MySQL/PostgreSQL/SQL Server
  按规范化主机与端口比较，SQLite 按源文件目录与目标目录的包含关系比较。目标应指向独立实例/服务器。
- 每次备份创建带本地时间戳的独立目标：服务器型数据库创建新数据库，名称为
  `dbpool_bak_<源标识>_<稳定哈希>_<YYYYMMDD_HHMMSS_mmm>`；SQLite 目标在配置的目录内创建同名 `.sqlite` 文件。
- 复制用户表、行数据、主键、唯一约束和非主键索引（包括非约束唯一索引）。跨引擎时按目标能力映射整数、无符号整数、
  浮点、定点、字符串、二进制、布尔、日期时间、JSON、UUID 等类型；主键/唯一约束或索引包含目标无法索引的列时，
  跳过该项并在 `lastWarnings` 告警。
- 同引擎目标额外复制视图、触发器、存储过程、函数，MySQL 还复制事件；源与目标为同一适配器时，对象定义会去除
  MySQL `DEFINER` 后执行。跨引擎目标跳过这些数据库专属对象并逐项告警，优先保证表数据在目标库可查询。
- 目标不支持 schema（SQLite/MySQL）时，源 schema 叠加到表名，例如 PostgreSQL `public.users` 在 SQLite 中为
  `public__users`，避免多 schema 同名表冲突。
- 源数据在一致性事务中读取：MySQL 使用 `REPEATABLE READ + START TRANSACTION WITH CONSISTENT SNAPSHOT`，
  PostgreSQL 使用 `REPEATABLE READ READ ONLY`，SQLite 使用事务，SQL Server 使用 `REPEATABLE READ` 事务。
  MySQL 非事务表（如 MyISAM）无法保证一致性，会在告警中注明。
- `maxBackups` 同时用于文件和数据库快照；数据库快照还受 `DbPool::SetSnapshotMaxCount()` 与
  `DbPool::SetSnapshotRetentionSeconds()` 管理。只清理同一源前缀、由本引擎生成的目标，清理旧快照失败仅告警，
  不删除本次成功快照。目标在校验、建表、写入、索引、同引擎对象任一步失败时会尽力删除本次新建对象；同时在文件+数据库模式中，
  一种形式失败不会丢弃另一种形式已成功的输出。
- 目标连接语义：MySQL 的 `database` 被忽略（使用管理员连接）；PostgreSQL 的 `database` 是管理员连接库，空时用
  `postgres`；SQL Server 使用配置/连接串连接后执行 `USE` 切换新库；SQLite 的 `path` 是放置快照文件的目录。
- 当前复制边界以表数据可用为优先：外键、CHECK 约束、列排序规则、索引前缀/表达式/部分筛选/INCLUDE 列、生成列表达式、
  用户定义类型/扩展类型和 MySQL 非事务表一致性不保证完全保留；生成/计算列通常按普通列复制数据并告警，无法映射的
  默认值表达式会被省略并告警。需要逐对象完全还原时仍应使用文件备份或数据库原生备份工具。
- 内置驱动位于各适配组件的 `*_Snapshot.cpp`；接口在公共头 `Common/include/DbPoolSnapshot.h`，安装后位于
  `${CMAKE_INSTALL_INCLUDEDIR}/DbPoolSnapshot.h`。新增适配器可实现 `DbPoolSnapshotDriver`，再通过 `DbPool` 注册。

快照驱动管理接口（`DbPool.h`）：

```cpp
Sql::DbPool& pool = Sql::DbPool::Instance();

// 注册或按 Name() 替换同名驱动；不区分大小写，空指针会被忽略
pool.RegisterSnapshotDriver(std::make_shared<MySnapshotDriver>());

// 查找驱动；不存在时返回空。目标适配器必须已注册，GetSnapshotDriver() 可用于预检查
std::shared_ptr<Sql::Detail::DbPoolSnapshotDriver> driver = pool.GetSnapshotDriver("mysql");

// 列出已注册驱动（小写、排序）；移除驱动（true 表示存在并被移除）
std::vector<std::string> names = pool.GetSnapshotDriverNames();
bool removed = pool.RemoveSnapshotDriver("mysql");
```

驱动注册表由进程内 `DbPool` 单例统一管理，内部使用互斥锁，适配组件自动注册与手工注册都走同一个注册表。
移除或替换驱动不会中断已持有驱动共享指针、正在执行的备份，新状态从下一次查找开始生效。

快照调度与保留策略接口（`DbPool.h`）：

```cpp
Sql::DbPool& pool = Sql::DbPool::Instance();

// 自动保存数据库快照的间隔（秒）；0 表示使用 StartBackup() 配置的 intervalSeconds
pool.SetSnapshotIntervalSeconds(3600);

// 同一源标识最多保留的数据库快照数量；0 表示不按数量限制
pool.SetSnapshotMaxCount(24);

// 数据库快照保留秒数；0 表示不按时间清理，例如这里设置 7 天
pool.SetSnapshotRetentionSeconds(7U * 24U * 60U * 60U);
```

- `SetSnapshotIntervalSeconds()` 设置数据库快照的自动保存间隔，默认 `0` 使用 `DbPoolBackupConfig::intervalSeconds`。
  仅影响 `DatabaseOnly` / `Both` 任务；`FileOnly` 仍使用配置间隔。`Both` 模式下文件备份和数据库快照属于同一次
  备份操作，共用该调度间隔。`StartBackup()` 启动后仍立即执行第一次备份。
- 运行期间修改自动保存间隔会唤醒正在等待的任务并按新间隔重新调度；设置是进程级覆盖值，也作用于之后启动的任务。
- 数量上限和保留时长只作用于数据库快照，不影响文件备份；默认值均为 `0`，保持原有只按 `maxBackups` 清理的行为。
- 数量上限是进程级策略，按同一源标识分别计数；与单次备份配置的 `DbPoolBackupConfig::maxBackups` 同时非零时取较小值。
- 时间清理依据快照名称中的本地创建时间戳；超过保留时长的历史快照在下次成功创建快照后删除。本次刚创建的快照始终保留，
  即使备份耗时超过保留时长也不会删除。
- 数量与时间清理都只针对同一源前缀；删除旧快照失败会写入 `lastWarnings`，不影响本次备份成功状态。

可选真实集成测试：

- `dbpool_mysql_snapshot_cross_smoke`：设置 `DBPOOL_SNAPSHOT_MYSQL_REAL_TEST=1` 及 `DBPOOL_SNAPSHOT_MYSQL_HOST` /
  `PORT` / `USER` / `PASSWORD` 后验证 SQLite↔MySQL；再提供 `DBPOOL_SNAPSHOT_MYSQL_TARGET_PORT` 指向另一 MySQL
  服务器时，额外验证 MySQL→MySQL 的视图、函数、存储过程、触发器、自增与数据复制。
- `dbpool_postgresql_snapshot_cross_smoke`：设置 `DBPOOL_SNAPSHOT_POSTGRES_REAL_TEST=1` 及
  `DBPOOL_SNAPSHOT_POSTGRES_HOST` / `PORT` / `USER` / `PASSWORD` 后验证 SQLite↔PostgreSQL；再提供
  `DBPOOL_SNAPSHOT_POSTGRES_TARGET_PORT` 指向另一 PostgreSQL 服务器时，额外验证 PostgreSQL→PostgreSQL 的视图、
  函数、触发器、标识列序列续接与数据复制。

### 统一 SELECT 缓存与热点表统计（默认启用）

`DbPool` 只维护一份缓存，默认配置位于 `DbPoolConfig::cache`：

```cpp
struct DbPoolCacheConfig
{
    bool enabled = true;                ///< 默认启用
    unsigned int hotWindowSeconds = 60; ///< 热点表统计的最近时间窗（秒）
    std::size_t hotTableCount = 1;      ///< 按最近修改频率选择前 N 张热点表
    std::size_t maxCachedRows = 1024;   ///< 统一缓存最多保存的行数（空结果条目按 1 行计）
    unsigned int cacheTtlSeconds = 24U * 60U * 60U; ///< 缓存行最后一次使用后的过期时间（秒），默认 24 小时
};
```

缓存行为：

- 连接池只有一份缓存，以完整 SQL 文本为键保存成功的 `SELECT` 结果，结果集按行保存。`DbPool::Query(sql)`、由 `DbPool`
  借出的 `Connection` 执行成功的 `SELECT`，以及热点表上的 `SelectCachedRow` 都读写这份缓存。所有条目共享
  `maxCachedRows` 行容量和 LRU；空结果条目按 1 行计，单个结果集超过容量时不缓存。每个行项在最后一次命中后
  `cacheTtlSeconds` 秒过期（默认 24 小时）；同一 SQL 仅在整组行都未过期时命中，命中会刷新整组行时间。
- `SelectCachedRow` 按主键条件生成 `select * from <table> where <主键条件>;`，只在表属于当前热点表时读写统一缓存。
  如果同一 SQL 已由 `DbPool::Query` 或借出连接缓存，则直接共享该条目；表不是热点表时只执行数据库查询，不读写缓存。
- 修改频率统计覆盖所有由当前 `DbPool` 管理的连接成功执行且能确定目标表的数据写入，包括缓存写接口、借出连接的
  `Insert` / `Update` / `Delete` / `DeleteWhere`，以及可识别出目标表的原始 `Query` / `QueryNoReturn` 写入
  （如常见的 `INSERT` / `REPLACE` / `UPDATE` / `DELETE` / `TRUNCATE` / `MERGE`）。按表在滑动时间窗内的修改次数选择前
  `hotTableCount` 张热点表；次数相同时最近修改的表优先。独立创建的 `Connection` 不参与。
- 任何成功的写入都会清空统一缓存（缓存按 SQL 文本存储，无法只清除某张表涉及的条目）。缓存写接口和借出连接的 DML
  辅助接口同步写穿数据库，成功后清空缓存并记录一次表修改；原始 SQL 写入识别到目标表时也会记录一次表修改。无法确定
  目标表的复杂 SQL 或 DDL 仍会清空统一缓存，但不计入表修改频率。
- `enabled` 为 `false` 时，所有缓存接口、`Query()` 和借出连接仍执行数据库操作，但不读写缓存、不记录和计入修改频率。
- 表必须有主键才能使用 `SelectCachedRow`（无主键返回 `InvalidParam`）；`primaryKey` 必须完整覆盖主键列，顺序不限，
  值不能为 NULL。
- 由 `DbPool` 借出的 `Connection` 执行成功的 `SELECT` 会写入统一缓存；其成功且能确定目标表的写入会计入修改频率。
  独立创建的 `Connection` 不参与连接池缓存和统计；外部直接改库、执行 DDL 或切换连接池后端后，应调用
  `InvalidateCachedTable(table)` 或 `ClearCache()`。
- 缓存仅在当前进程内有效，不保证与其他进程的写入一致；多进程同时写同一张表时，需要在写后主动失效或缩短时间窗。
- `init` 和 `shutdown` 会清空统一缓存与修改频率统计；启用缓存时 `hotWindowSeconds`、`hotTableCount`、
  `maxCachedRows`、`cacheTtlSeconds` 都必须大于 0，否则 `init` 返回 `InvalidParam`。

缓存接口（[DbPool.h](source/include/DbPool.h)）：

- `SelectCachedRow(table, primaryKey, cacheHit)`：按主键读取一行；仅在表属于当前热点表时使用统一缓存，命中时直接返回，
  未命中时回源并将成功结果写入同一 SQL 缓存；非热点表只执行数据库查询。`cacheHit` 可传空；返回 `QueryResult`。
- `InsertCachedRow(table, fields)`：写穿插入一行，成功后清空统一缓存并记录一次修改；返回 `Connection::Insert()` 结果。
- `UpdateCachedRow(table, fields, primaryKey)`：按主键写穿更新一行，成功后清空统一缓存并记录一次修改。
- `DeleteCachedRow(table, primaryKey)`：按主键写穿删除一行，成功后清空统一缓存并记录一次修改。
- `Query(sql, cacheHit)`：先查连接池统一缓存，未命中再自动借出连接执行；只缓存成功的 `SELECT` 结果，
  整组行都未过期才命中。
- 借出的 `Connection`：使用 `Query` / `Select*` 成功执行 `SELECT` 后，相同 SQL 的 `DbPool::Query()` 可直接命中；
  成功的写入会清空缓存。独立 `Connection` 的查询不会进入连接池缓存。
- `InvalidateCachedTable(table)`：清空整个统一缓存（不重置修改频率统计）；缓存按 SQL 文本存储，不区分指定表。
- `ClearCache()`：清空统一缓存和修改频率统计。

使用示例：

```cpp
Sql::DbPoolConfig poolConfig;
poolConfig.cache.enabled = true;
poolConfig.cache.hotWindowSeconds = 60;
poolConfig.cache.hotTableCount = 1;
poolConfig.cache.maxCachedRows = 1024;
poolConfig.cache.cacheTtlSeconds = 24U * 60U * 60U;

Sql::DbPool& pool = Sql::DbPool::Instance();
pool.init<Sql::SQLite::Connection>(poolConfig, sqliteConfig);

// 写穿数据库，成功后清空统一缓存并记录修改
pool.InsertCachedRow("users", {{"id", "1"}, {"name", "alice"}});
pool.UpdateCachedRow("users", {{"name", "alice2"}}, {{"id", "1"}});

bool hit = false;
Sql::QueryResult row = pool.SelectCachedRow("users", {{"id", "1"}}, &hit); // 首次未命中并回源
row = pool.SelectCachedRow("users", {{"id", "1"}}, &hit);                   // 热点表命中统一缓存
pool.InvalidateCachedTable("users"); // 独立连接、外部进程改库或 DDL 后手动清空缓存
```

### 常用参数

| 选项 | 默认 | 说明 |
| ---- | ---- | ---- |
| `DBPOOL_BUILD_SHARED` | `ON` | `ON` 动态库；`OFF` 静态库 |
| `DBPOOL_BUILD_EXAMPLE` | `ON` | 构建独立演示程序 `dbpool_demo`（需要 MySQL 适配组件） |
| `DBPOOL_BUILD_TESTS` | `OFF` | 构建冒烟测试 |
| `DBPOOL_BUILD_MYSQL` | `ON` | 构建 MySQL 适配组件 `dbpool-mysql`；找不到客户端时自动跳过 |
| `DBPOOL_BUILD_SQLITE` | `ON` | 构建 SQLite 适配组件 `dbpool-sqlite`；找不到 `unofficial-sqlite3` 时自动跳过 |
| `DBPOOL_BUILD_POSTGRESQL` | `ON` | 尝试构建 PostgreSQL 适配组件 `dbpool-postgresql`；找不到 libpq 时自动跳过 |
| `DBPOOL_BUILD_SQLSERVER` | `ON` | 构建 SQL Server 适配组件 `dbpool-sqlserver`（ODBC）；找不到 ODBC SDK 时自动跳过 |

---

## 🔑 关键实现

### DbPool 核心流程

各适配组件提供对应后端的单连接与配置；SQLite 和 PostgreSQL 适配组件还提供备份组件实现。通过
`Sql::DbPool::Instance()` 获取懒汉单例后，通过 `init<TConnection>(poolConfig, connectionConfig)` 指定连接类型
和配置即可复用通用连接池。

```
获取连接 GetConnection() -> shared_ptr<Connection>
  ├─ 空闲队列（池强持有）有连接？→ 移动 shared_ptr 取出，登记 weak_ptr，返回 shared_ptr
  ├─ 无空闲且未达上限？→ 新建后用 shared_ptr 返回，登记 weak_ptr
  └─ 无空闲且已达上限？→ 返回空指针 → 进入等待队列

归还连接 ReConnection(shared_ptr<Connection>)
  ├─ Ping 失败？→ 移除旧借出记录并重建连接
  ├─ 有等待者？→ shared_ptr 交给等待回调，池继续只保留 weak_ptr
  └─ 无等待者？→ 移除 weak_ptr 跟踪，shared_ptr 入空闲队列（池恢复强持有）并更新最后使用时间

监控线程 MonitorLoop()
  └─ 定时巡检（5~60s）→ 回收空闲超时的临时连接，并清理已失效的借出 weak_ptr

通用备份线程（默认关闭）
├─ StartBackup() / init 时 backup.enabled=true → 立即备份一次，之后按 intervalSeconds 周期备份
├─ DbPool 调用已注册的 DbPoolBackupBase → SQLite 使用 sqlite3_backup_*；MySQL 使用 mysqldump；PostgreSQL 使用 pg_dump
└─ StopBackup() / shutdown() → 通知停止并 join，等待当前备份完成

统一 SELECT 缓存（默认启用，按行保存）
├─ DbPool::Query / 借出的 Connection 成功 SELECT → 按 SQL 文本查/写同一份缓存
├─ SelectCachedRow（仅热点表）→ 按生成的主键 SELECT SQL 查/写同一份缓存
├─ 所有条目共享 maxCachedRows 行容量、LRU 与 cacheTtlSeconds 滑动 TTL；整组行有效才命中
├─ 写入 → 成功后清空统一缓存；能确定目标表时记录修改频率
└─ 滑动时间窗统计 → 取最近修改最频繁的前 hotTableCount 张热点表，决定 SelectCachedRow 是否使用缓存
```

### 等待队列上限

`WaitForConnection()` 在没有空闲连接时会把回调排入等待队列；等待数量达到 `waitQueueMax`（默认 1000）后，
新的等待请求返回 `WaitQueueFull`。未初始化或已关闭的连接池返回 `NotInitialized`。

---

## 📋 TODO

- [x] 拆出通用单连接接口，并封装 MySQL / SQLite / PostgreSQL / SQL Server 四个 C API 单连接
- [x] 拆分为 1 + n 个组件：通用连接池核心组件 `dbpool::core` + 按需数据库适配组件（vcpkg 通过 features 选择）
- [ ] 日志归档（`InsertLog`）
- [ ] 慢查询日志与统计
