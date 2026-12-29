# DbPool — 通用数据库连接池核心 + 可插拔数据库适配组件（1 + n）

> 1 个不依赖任何数据库客户端的通用连接池核心组件（`dbpool` / `dbpool::core`），
> 加上 MySQL / SQLite / PostgreSQL / SQL Server 四个可独立安装的适配组件；只装自己用到的数据库即可。
> RPC 微服务同样直接使用通用 `Sql::DbPool` 与 MySQL 适配组件。

![C++](https://img.shields.io/badge/C++-17-%2300599C?style=flat-square&logo=c%2B%2B)
![MySQL](https://img.shields.io/badge/MySQL-8-%234479A1?style=flat-square&logo=mysql)
![SQLite](https://img.shields.io/badge/SQLite-3-%23003B57?style=flat-square&logo=sqlite)
![PostgreSQL](https://img.shields.io/badge/PostgreSQL-18-%23336791?style=flat-square&logo=postgresql)
![SQL Server](https://img.shields.io/badge/SQL%20Server-ODBC-CC2927?style=flat-square&logo=microsoftsqlserver)
![Boost](https://img.shields.io/badge/Boost-Asio-%23F6822B?style=flat-square&logo=boost)
![Protobuf](https://img.shields.io/badge/Protobuf-7-%234285F4?style=flat-square&logo=google)

---

## 📖 概述

DbPool 将数据库访问拆成**通用单连接接口**、四个**单连接封装**和一个以 `Connection` 为抽象、
通过连接类型模板参数接入具体后端的**通用连接池 `DbPool`**，只对数据库官方 C API 做薄封装：

- **1 + n 组件拆分**：核心组件 `dbpool` 只含通用连接池和 `Connection`、`ConnectionConfig`、`QueryResult`、
  `QueryTable`、`DbPoolConfig` 等公共接口与类型，不依赖任何数据库客户端；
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
- **通用连接池**（`source/include/DbPool.h` / `source/source/DbPool.cpp`）：`Sql::DbPool` 完成预创建、
  等待队列、空闲回收与 Ping 失败重建；`init<TConnection>(poolConfig, connectionConfig)` 指定后端连接类型和配置，
  连接池采用懒汉单例，空闲连接由池强持有，借出期间只保存 `weak_ptr`，并通过 `GetConnection()` 返回 `shared_ptr`。
- **RPC 微服务**（`source/`）：使用 `Sql::DbPool` 创建连接池，通过 MySQL 适配组件提供连接，经 TCP + Protobuf 提供服务。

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

   Sql::DbPool（source/include/DbPool.h）+ MySQL 适配组件 → source/ MySQL RPC 微服务
```

---

## ✨ 功能特性

- 🗄️ **通用连接池 DbPool** — 以 `Connection` 和模板连接类型为接口，完成预创建、等待队列限流、空闲回收与 Ping 失败重建
- 📦 **1 + n 独立组件** — 核心连接池 `dbpool::core` 无数据库依赖；每个数据库适配组件只携带自己的客户端依赖
- 🧩 **四个单连接封装** — MySQL、SQLite、PostgreSQL、SQL Server 各自封装官方 C API / ODBC 的连接、Ping 与查询
- 🔌 **通用单连接接口** — `Connection` 统一 `Ping / QueryNoReturn / Query`，`Query` 返回通用 `QueryResult`
- 🧾 **统一查询结果** — `Query(sql)` 返回 `Sql::QueryResult`（`data` 为 `Sql::QueryData`，包含 `table` 表结构与列约束和 `rows` 二维数据行，`status` 为 `Sql::QueryStatus` 状态码，另含 `ok`、错误与附加信息）
- 🧵 **线程池并发执行** — RPC 微服务可配置线程数，业务任务异步并发执行
- 🔐 **配置中心接入** — 由配置中心（ServiceID=4）下发 MySQL 连接参数，支持热更新配置
- 🔌 **TCP 长连接** — 基于 Boost.Asio / jyoushitou-commonnet 的独立 TCP RPC 服务

---

## 📁 目录结构

```
DbPool/
├── CMakeLists.txt                     # 顶层工程
├── Common/                            # ★ 通用层
│   ├── include/
│   │   ├── Common.h                  # 公共基础类型：状态、字段类型、值、条件、分页
│   │   ├── Connection.h              # 通用连接基类
│   │   ├── DbPoolConfig.h            # 连接配置与连接池配置
│   │   ├── QueryResult.h             # 查询行、查询数据与通用查询结果
│   │   └── QueryTable.h              # 表结构、列约束、列默认值与表结构映射
│   └── source/Connection.cpp         # 公共元数据实现
├── MySQL/                             # ★ MySQL 单连接（适配组件）
│   ├── include/                       # MySQL_Connection.h
│   └── source/                        # MySQL_Connection.cpp
├── SQLite/                            # ★ SQLite 单连接
│   ├── include/                       # SQLite_Connection.h
│   └── source/                        # SQLite_Connection.cpp
├── PostgreSQL/                        # ★ PostgreSQL 单连接
│   ├── include/                       # PostgreSQL_Connection.h
│   └── source/                        # PostgreSQL_Connection.cpp
├── SQLServer/                         # ★ SQL Server 单连接（ODBC C API）
│   ├── include/                       # SQLServer_Connection.h
│   └── source/                        # SQLServer_Connection.cpp
├── example/                           # 演示程序与测试（dbpool_demo / dbpool_smoke / sqlite_smoke / postgresql_smoke / sqlserver_smoke / dbpool_pool_smoke）
├── cmake/                             # DbPoolLibrary.cmake / 查找模块 / 1+n 组件配置模板
├── ports/jyoushitou-dbpool/           # vcpkg 覆盖端口（features: mysql/sqlite/postgresql/sqlserver）
├── source/                            # MySQL RPC 微服务（可选目标）
│   ├── main.cpp                       # 服务入口（默认端口 60908）
│   ├── include/SQLWork.h              # RPC 业务声明
│   ├── include/DbPool.h               # ★ 通用连接池声明
│   ├── source/SQLWork.cpp
│   ├── source/DbPool.cpp              # ★ 通用连接池实现
│   └── CMakeLists.txt
└── README.md
```

---

## 🧩 消息协议

基于 Protobuf 的 `sql_node` 消息，通过 TCP 传输：

| type | 含义             | 处理方式                              |
| ---- | ---------------- | ------------------------------------- |
| 0    | 握手信息         | 回复确认                              |
| 1    | 配置中心下发配置 | 校验后应用连接参数并初始化连接池      |
| >1   | 业务请求         | 构建任务 → 线程池 + 连接池执行 → 回复 |

### 配置消息（type=1）

由配置中心（`ConfigServiceID=4`）下发 `sql_init`：

```protobuf
message sql_init {
    string ip = 1;
    uint32 port = 2;
    string user = 3;
    string password = 4;
    string db = 5;
    uint32 initsize = 6;      // 初始连接数
    uint32 maxsize = 7;       // 最大连接数
    uint32 timemax = 8;       // 空闲回收时间
    uint32 timeout = 9;       // 连接超时
    uint32 threadpoolsize = 10; // 线程池线程数
    uint32 Wait_Queue_Max = 11; // 等待队列上限（0 按默认 10 处理）
}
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
- SQLite 适配：vcpkg 组件 `sqlite3`（导入目标 `unofficial::sqlite3::sqlite3`）
- PostgreSQL 适配：`libpq`（如 `vcpkg install libpq:x64-windows`）
- SQL Server 适配：ODBC SDK + SQL Server ODBC 驱动；Windows SDK 自带 `sql.h` / `sqlext.h` /
  `odbc32.lib`，运行时需要安装 Microsoft ODBC Driver 17/18 for SQL Server（或通过 `connectionString` 指定其他 ODBC 驱动）
- 仅微服务目标还需要：`jyoushitou-commonnet`（导入目标 `jyoushitou::Net::Server`，内部依赖 Boost.Asio）、`protobuf`（含 protoc）、仓库外的 `ThreadPool` 头文件与 `.proto` 协议源文件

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

# 需要构建 RPC 微服务时：
vcpkg install jyoushitou-commonnet:x64-windows ^
  --overlay-ports=<Net仓库>/ports ^
  --overlay-ports=<Utils仓库>/ports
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
- `DBPOOL_BUILD_TESTS=ON` 时，`dbpool_smoke` / `dbpool_sqlite_smoke` / `dbpool_pool_smoke` / `dbpool_postgresql_smoke` / `dbpool_sqlserver_smoke`（对应的适配组件已构建时）也统一放在 `build/example/Release/`，可运行 `ctest --test-dir build -C Release`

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

> 微服务目标（`source/`，默认端口 60908）已迁移到 vcpkg 的 `jyoushitou-utils` / `jyoushitou-commonnet`，需显式开启：
> `cmake -B build -DDBPOOL_BUILD_MYSQL_SERVICE=ON`
> 构建产物为 `build/source/Release/dbpool_mysql_service.exe`。它还会自动查找 `Common_CPP/ThreadPool/include/ThreadPool.h`
> 与 `WebServer/proto/source/{Common,MySQL,User}.proto`，找不到时用 `-DDBPOOL_COMMON_DIR=<目录>` /
> `-DDBPOOL_PROTO_SOURCE_DIR=<目录>` 指定；协议代码由 vcpkg 的 `protoc` 重新生成。

---

## 📦 dbpool 组件用法

### 方式一：CMake 安装后 `find_package`（核心 + 适配组件）

```bash
cmake --install build --config Release --prefix D:/sdk/dbpool
```

安装后是 1 + n 个 CMake 组件（位于 `lib/cmake/<组件名>/`）：

| 组件名 | CMake 目标 | 内容 | 额外依赖 |
| ------ | ---------- | ---- | -------- |
| `dbpool` | `dbpool::core` | 通用连接池 / `Connection` / `ConnectionConfig` / `QueryResult` / `QueryTable` / `DbPoolConfig` | 仅 Utils、Threads |
| `dbpool-mysql` | `dbpool::mysql` | MySQL 单连接 | MySQL 客户端 |
| `dbpool-sqlite` | `dbpool::sqlite` | SQLite 单连接 | sqlite3 |
| `dbpool-postgresql` | `dbpool::postgresql` | PostgreSQL 单连接 | libpq |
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
- `DbPoolConfig.h`：`ConnectionConfig` 与 `DbPoolConfig`。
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
if (pool.init<Sql::MySQL::Connection>(poolConfig, connectionConfig))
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

连接池析构时会先调用 `Close()` 关闭空闲连接、以及 `leasedConnections_` 中仍能锁定成功的借出连接，再释放空闲队列
和弱引用记录。借出连接的对象内存仍由调用方持有的 `shared_ptr` 管理，最后一个 `shared_ptr` 释放后才真正销毁；
此时连接已经失效，不能继续使用。析构过程中不得有其他线程同时访问这些连接。注意，显式 `shutdown()` 仍按原语义
要求先归还全部借出连接，否则返回 `false`；主动关闭借出连接发生在连接池对象析构时。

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
| `DBPOOL_BUILD_MYSQL_SERVICE` | `OFF` | 构建 RPC 微服务（需要 MySQL 适配组件） |
| `DBPOOL_COMMON_DIR` | 自动查找 | 微服务：含 `ThreadPool/include/ThreadPool.h` 的公共组件目录 |
| `DBPOOL_PROTO_SOURCE_DIR` | 自动查找 | 微服务：含 `Common.proto` / `MySQL.proto` / `User.proto` 的目录 |

---

## 🔑 关键实现

### DbPool 核心流程

MySQL / SQLite / PostgreSQL / SQL Server 适配组件都只提供单连接对象；通过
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
```

### 限流保护

当连接池耗尽且等待队列超过 `Wait_Queue_Max`（默认 10）时，新的请求会立即收到 `"服务器繁忙，请稍后重试"` 的回复，保障服务稳定性。

---

## 📋 TODO

- [x] 拆出通用单连接接口，并封装 MySQL / SQLite / PostgreSQL / SQL Server 四个 C API 单连接
- [x] 拆分为 1 + n 个组件：通用连接池核心组件 `dbpool::core` + 按需数据库适配组件（vcpkg 通过 features 选择）
- [x] 微服务源码迁移到 vcpkg 的 `jyoushitou-utils` / `jyoushitou-commonnet` 新接口（微服务目标仍为可选项）
- [ ] `ThreadPool` 也拆分为独立 vcpkg 组件，并让微服务默认参与构建
- [ ] 更多业务类型支持（注册、登录、设备管理等）
- [ ] 日志归档（`InsertLog`）
- [ ] 配置中心 Token 校验（当前仅校验 ServiceID）
- [ ] 用户密码加密存储
- [ ] 慢查询日志与统计
