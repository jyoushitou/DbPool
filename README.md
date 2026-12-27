# DbPool — MySQL 连接池 + 多数据库单连接封装

> 通用单连接接口 + MySQL / SQLite / PostgreSQL / SQL Server 四个 C API 连接封装；原有 MySQLPool 继续供 RPC 微服务使用。

![C++](https://img.shields.io/badge/C++-17-%2300599C?style=flat-square&logo=c%2B%2B)
![MySQL](https://img.shields.io/badge/MySQL-8-%234479A1?style=flat-square&logo=mysql)
![SQLite](https://img.shields.io/badge/SQLite-3-%23003B57?style=flat-square&logo=sqlite)
![PostgreSQL](https://img.shields.io/badge/PostgreSQL-18-%23336791?style=flat-square&logo=postgresql)
![SQL Server](https://img.shields.io/badge/SQL%20Server-ODBC-CC2927?style=flat-square&logo=microsoftsqlserver)
![Boost](https://img.shields.io/badge/Boost-Asio-%23F6822B?style=flat-square&logo=boost)
![Protobuf](https://img.shields.io/badge/Protobuf-7-%234285F4?style=flat-square&logo=google)

---

## 📖 概述

DbPool 将数据库访问拆成**通用单连接接口**、四个**单连接封装**和一个以 `IConnection` 为抽象、
通过连接工厂接入具体后端的**通用连接池 `DbPool`**，只对数据库官方 C API 做薄封装：

- **通用层**（[Common/include](Common/include)）：`Sql::IConnection` 约定
  `Ping / QueryNoReturn / Query` 以及临时连接标记、最后使用时间；`Sql::QueryResult` 提供
  与数据库无关的 `columns + rows` 结果。
- **单连接封装**（根目录 `MySQL/`、`SQLite/`、`PostgreSQL/`、`SQLServer/`）：分别提供
  `Sql::MySQL::Connection`、`Sql::SQLite::Connection`、`Sql::PostgreSQL::Connection`、
  `Sql::SQLServer::Connection`，直接调用 MySQL C API / SQLite3 C API / libpq C API /
  ODBC C API 建立连接并执行 SQL。
- **通用连接池**（`source/include/DbPool.h` / `source/body/DbPool.cpp`）：`Sql::DbPool` 完成预创建、
  等待队列、空闲回收与 Ping 失败重建；`init(config, factory)` 的连接工厂用来创建各后端 `Connection`。
- **MySQLPool**（`MySQL/include/MySQL_Pool.h`）：保留原 API，内部把连接池逻辑委托给 `Sql::DbPool`。
- **RPC 微服务**（`source/`）：继续使用 MySQLPool / MySQL 连接，通过 TCP + Protobuf 提供服务。

> 旧名字 `Sql::Connection` 是 `Sql::MySQL::Connection` 的 `using` 别名；`Sql::MySQLPool`、
> `Sql::MySQLTask` 保持原名。

---

## 🏗️ 架构设计

```
                    Sql::IConnection / Sql::QueryResult
                         （Common/include 通用单连接层）
             ┌──────────────────────┼─────────────────────────┐
             ▼                      ▼                         ▼
   Sql::MySQL::Connection  Sql::SQLite::Connection  Sql::PostgreSQL::Connection
     mysql_init /           sqlite3_open_v2 /          PQconnectdbParams /
     mysql_real_connect     sqlite3_prepare_v2         PQexec
                       Sql::SQLServer::Connection（ODBC）
                         SQLDriverConnect / SQLExecDirect

   Sql::DbPool（source/include/DbPool.h）← Sql::MySQLPool → source/ MySQL RPC 微服务
```

---

## ✨ 功能特性

- 🗄️ **通用连接池 DbPool** — 以 `IConnection` 和连接工厂为接口，完成预创建、等待队列限流、空闲回收与 Ping 失败重建
- 🧩 **四个单连接封装** — MySQL、SQLite、PostgreSQL、SQL Server 各自封装官方 C API / ODBC 的连接、Ping 与查询
- 🔌 **通用单连接接口** — `IConnection` 统一 `Ping / QueryNoReturn / Query`，`Query` 返回通用 `QueryResult`
- 🧾 **统一查询结果** — `Query(sql)` 返回 `Sql::QueryResult`（列名、行、NULL、错误信息）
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
│   │   ├── IConnection.h              # 连接抽象与公共元数据
│   │   └── QueryResult.h              # 通用查询结果
│   └── source/IConnection.cpp         # 公共元数据实现
├── MySQL/                             # ★ MySQL 单连接 + 原有 MySQLPool
│   ├── include/                       # MySQL_Connection.h / MySQL_Pool.h
│   └── source/                        # MySQL_Connection.cpp / MySQL_Pool.cpp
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
├── cmake/                             # DbPoolLibrary.cmake / 查找模块 / 包配置 / 打包脚本
├── ports/dbpool/                      # vcpkg 覆盖端口
├── source/                            # MySQL RPC 微服务（可选目标）
│   ├── main.cpp                       # 服务入口（默认端口 60908）
│   ├── include/SQLWork.h              # RPC 业务声明
│   ├── include/DbPool.h               # ★ 通用连接池声明
│   ├── body/SQLWork.cpp
│   ├── body/DbPool.cpp                # ★ 通用连接池实现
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

- C++17 编译器
- MySQL 8.0（含 `include/mysql.h` 与 `lib/libmysql.lib`）
- vcpkg 包 `jyoushitou-utils`（导入目标 `jyoushitou::Utils`）—— 统一的日志/IO 组件
- vcpkg 包 `sqlite3`（导入目标 `unofficial::sqlite3::sqlite3`）—— SQLite 后端，默认参与构建
- `libpq` —— PostgreSQL 后端；找不到时 CMake 自动跳过该后端，需要时执行 `vcpkg install libpq:x64-windows`
- **ODBC SDK + SQL Server ODBC 驱动** —— SQL Server 后端；Windows SDK 自带 `sql.h` / `sqlext.h` /
  `odbc32.lib`，运行时需要安装 Microsoft ODBC Driver 17/18 for SQL Server（或通过 `connectionString` 指定其他 ODBC 驱动）
- 仅微服务目标还需要：`jyoushitou-commonnet`（导入目标 `jyoushitou::Net::Server`，内部依赖 Boost.Asio）、`protobuf`（含 protoc）、仓库外的 `ThreadPool` 头文件与 `.proto` 协议源文件

```bash
vcpkg install jyoushitou-utils:x64-windows --overlay-ports=<Utils仓库>/ports
vcpkg install sqlite3:x64-windows
# PostgreSQL 后端需要时：
vcpkg install libpq:x64-windows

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

产物：

- `build/Release/dbpool.lib` + `dbpool.dll`（Linux 为 `libdbpool.so`）
- `build/example/Release/dbpool_demo.exe` —— **独立可运行的演示程序**
- `build/dbpool-1.0.0/` —— 扁平交付目录：头文件（复制）+ 库（编译产物）在同一个文件夹
- `DBPOOL_BUILD_TESTS=ON` 时，`dbpool_smoke` / `dbpool_sqlite_smoke` / `dbpool_pool_smoke` / `dbpool_postgresql_smoke` / `dbpool_sqlserver_smoke` 也统一放在 `build/example/Release/`，可运行 `ctest --test-dir build -C Release`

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

### 方式一：扁平目录（复制即用）

`build/dbpool-1.0.0/` 里是头文件与库，整目录拷走即可（公共头文件平铺，`/I.` 即可包含）：

```
build/dbpool-1.0.0/
├── IConnection.h / QueryResult.h / DbPool.h                 # 通用单连接接口、查询结果与连接池
├── MySQL_Pool.h / MySQL_Connection.h                        # MySQL 连接与原有连接池
├── SQLite_Connection.h                                      # SQLite 单连接
├── PostgreSQL_Connection.h                                  # PostgreSQL 单连接
├── SQLServer_Connection.h                                   # SQL Server 单连接（ODBC C API）
├── dbpool.lib / dbpool.dll              # 编译产物
├── Utils.h / Exit.h / Out.h / Utils.lib / Utils.dll   # 依赖组件（随包附带）
├── Out/ File/ ServiceID/ Time/          # Utils 子目录头文件（与 Utils.h 一起使用）
├── mysql.h / ... / mysql/               # MySQL 客户端头文件
├── libmysql.lib / libmysql.dll
└── README.txt                           # 目录内自带用法说明
```

```bat
cl /std:c++17 /EHsc /I. demo.cpp /link dbpool.lib libmysql.lib Utils.lib
```

使用 SQLite 后端时还需要链接交付目录中的 `sqlite3.lib`（并带上对应的 `sqlite3.dll`）。
使用 SQL Server 后端时链接系统的 `odbc32.lib`（Linux 使用 unixODBC 的 `odbc` 库）。

### 方式二：CMake 安装后 `find_package`

```bash
cmake --install build --config Release --prefix D:/sdk/dbpool
```

```cmake
find_package(dbpool CONFIG REQUIRED)
target_link_libraries(app PRIVATE dbpool::dbpool)
```

### 方式三：vcpkg 覆盖端口

```bash
vcpkg install dbpool:x64-windows ^
  --overlay-ports=<本仓库>/ports ^
  --overlay-ports=<Utils仓库>/ports
```

### 单连接用法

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
        // result.columns[i] 是列名，result.rows[r][i] 是 std::optional<std::string>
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

// MySQL 单连接：Sql::Connection 与 Sql::MySQL::Connection 是同一类型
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
sqlServerConfig.server = "127.0.0.1";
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

`Sql::QueryResult` 定义在 `Common/include/QueryResult.h`：`ok` 表示执行成功，`error` 是失败原因，
`columns` 是列名，`rows` 是 `std::optional<std::string>` 的二维数组（SQL NULL 对应 `std::nullopt`）。
SQLite 的 `:memory:` 数据库只存在于当前连接实例中。

### 常用参数

| 选项 | 默认 | 说明 |
| ---- | ---- | ---- |
| `DBPOOL_BUILD_SHARED` | `ON` | `ON` 动态库；`OFF` 静态库 |
| `DBPOOL_BUILD_EXAMPLE` | `ON` | 构建独立演示程序 `dbpool_demo` |
| `DBPOOL_BUILD_TESTS` | `OFF` | 构建冒烟测试 |
| `DBPOOL_BUILD_BUNDLE` | `ON` | 生成扁平交付目录 |
| `DBPOOL_BUNDLE_DIR` | `<build>/dbpool-<版本>` | 交付目录位置 |
| `DBPOOL_BUNDLE_WITH_MYSQL` | `ON` | 交付目录附带 MySQL 客户端头文件/库 |
| `DBPOOL_BUNDLE_WITH_UTILS` | `ON` | 交付目录附带 `jyoushitou-utils` 的完整头文件树/库 |
| `DBPOOL_BUILD_MYSQL_SERVICE` | `OFF` | 构建 RPC 微服务 |
| `DBPOOL_BUILD_SQLITE` | `ON` | 构建 SQLite 单连接封装（需要 `unofficial-sqlite3`） |
| `DBPOOL_BUILD_POSTGRESQL` | `ON` | 尝试构建 PostgreSQL 单连接封装；找不到 libpq 时自动跳过 |
| `DBPOOL_BUILD_SQLSERVER` | `ON` | 构建 SQL Server（ODBC）单连接封装；找不到 ODBC SDK 时自动跳过 |
| `DBPOOL_COMMON_DIR` | 自动查找 | 微服务：含 `ThreadPool/include/ThreadPool.h` 的公共组件目录 |
| `DBPOOL_PROTO_SOURCE_DIR` | 自动查找 | 微服务：含 `Common.proto` / `MySQL.proto` / `User.proto` 的目录 |

---

## 🔑 关键实现

### MySQLPool 核心流程（原有，仅 MySQL）

SQLite / PostgreSQL / SQL Server 只提供上面的单连接对象，没有各自专用的连接池；可以通过
`Sql::DbPool::init(config, factory)` 传入连接工厂，复用通用连接池。

```
获取连接 GetConnection()
  ├─ 队列有空闲？→ 直接取出
  ├─ 队列空且未达上限？→ 临时创建新连接
  └─ 队列空且已达上限？→ 返回 nullptr → 进入等待队列

归还连接 ReConnection()
  ├─ Ping 失败？→ 删除重建
  ├─ 有等待者？→ 连接所有权转移给等待回调
  └─ 无等待者？→ 入池并更新最后使用时间

监控线程 MonitorLoop()
  └─ 定时巡检（5~60s）→ 回收空闲超时的临时连接
```

### 限流保护

当连接池耗尽且等待队列超过 `Wait_Queue_Max`（默认 10）时，新的请求会立即收到 `"服务器繁忙，请稍后重试"` 的回复，保障服务稳定性。

---

## 📋 TODO

- [x] 拆出通用单连接接口，并封装 MySQL / SQLite / PostgreSQL / SQL Server 四个 C API 单连接
- [x] 微服务源码迁移到 vcpkg 的 `jyoushitou-utils` / `jyoushitou-commonnet` 新接口（微服务目标仍为可选项）
- [ ] `ThreadPool` 也拆分为独立 vcpkg 组件，并让微服务默认参与构建
- [ ] 更多业务类型支持（注册、登录、设备管理等）
- [ ] 日志归档（`InsertLog`）
- [ ] 配置中心 Token 校验（当前仅校验 ServiceID）
- [ ] 用户密码加密存储
- [ ] 慢查询日志与统计
