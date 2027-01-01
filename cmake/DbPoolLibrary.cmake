# ============================================================================
# cmake/DbPoolLibrary.cmake —— 通用连接池核心 + 各数据库适配组件（1 + n）
#
# 库目标：
#   dbpool_core          通用连接池 / Connection / QueryResult / QueryTable（不依赖任何数据库客户端）
#   dbpool_mysql         MySQL 适配（DBPOOL_BUILD_MYSQL）
#   dbpool_sqlite        SQLite 适配（DBPOOL_BUILD_SQLITE）
#   dbpool_postgresql    PostgreSQL 适配（DBPOOL_BUILD_POSTGRESQL）
#   dbpool_sqlserver     SQL Server ODBC 适配（DBPOOL_BUILD_SQLSERVER）
#
# 安装后是 1 + n 个 CMake 组件，使用方只 find_package 自己需要的适配组件：
#   find_package(dbpool CONFIG REQUIRED)              -> dbpool::core
#   find_package(dbpool-mysql CONFIG REQUIRED)         -> dbpool::mysql
#   find_package(dbpool-sqlite CONFIG REQUIRED)        -> dbpool::sqlite
#   find_package(dbpool-postgresql CONFIG REQUIRED)    -> dbpool::postgresql
#   find_package(dbpool-sqlserver CONFIG REQUIRED)     -> dbpool::sqlserver
# ============================================================================

set(DBPOOL_SOURCE_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
get_filename_component(DBPOOL_SOURCE_ROOT "${DBPOOL_SOURCE_ROOT}" ABSOLUTE)
set(DBPOOL_CMAKE_MODULE_DIR "${CMAKE_CURRENT_LIST_DIR}")
if(NOT "${DBPOOL_CMAKE_MODULE_DIR}" IN_LIST CMAKE_MODULE_PATH)
    list(APPEND CMAKE_MODULE_PATH "${DBPOOL_CMAKE_MODULE_DIR}")
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(NOT DEFINED DBPOOL_VERSION)
    set(DBPOOL_VERSION "1.0.0")
endif()

# 独立 include 本文件的兜底选项；根 CMakeLists.txt 已定义时不会覆盖
if(NOT DEFINED DBPOOL_BUILD_SHARED)
    option(DBPOOL_BUILD_SHARED "构建动态库（.dll/.so）；OFF 则构建静态库" ON)
endif()
if(NOT DEFINED DBPOOL_BUILD_MYSQL)
    option(DBPOOL_BUILD_MYSQL "构建 MySQL 适配组件（找不到 MySQL 客户端时跳过）" ON)
endif()
if(NOT DEFINED DBPOOL_BUILD_SQLITE)
    option(DBPOOL_BUILD_SQLITE "构建 SQLite 适配组件（找不到 sqlite3 时跳过）" ON)
endif()
if(NOT DEFINED DBPOOL_BUILD_POSTGRESQL)
    option(DBPOOL_BUILD_POSTGRESQL "构建 PostgreSQL 适配组件（找不到 libpq 时跳过）" ON)
endif()
if(NOT DEFINED DBPOOL_BUILD_SQLSERVER)
    option(DBPOOL_BUILD_SQLSERVER "构建 SQL Server 适配组件（找不到 ODBC SDK 时跳过）" ON)
endif()

set(DBPOOL_HAS_MYSQL OFF)
set(DBPOOL_HAS_SQLITE OFF)
set(DBPOOL_HAS_POSTGRESQL OFF)
set(DBPOOL_HAS_SQLSERVER OFF)

find_package(Threads REQUIRED)
find_package(jyoushitou-utils CONFIG REQUIRED)

if(DBPOOL_BUILD_MYSQL)
    find_package(MySQLClient QUIET)
    if(MySQLClient_FOUND)
        set(DBPOOL_HAS_MYSQL ON)
    else()
        message(STATUS "未找到 MySQL 客户端，跳过 MySQL 适配组件（可用 -DDBPOOL_BUILD_MYSQL=OFF 显式关闭）")
    endif()
endif()

if(DBPOOL_BUILD_SQLITE)
    find_package(unofficial-sqlite3 CONFIG QUIET)
    if(TARGET unofficial::sqlite3::sqlite3)
        set(DBPOOL_HAS_SQLITE ON)
    else()
        message(STATUS "未找到 SQLite3，跳过 SQLite 适配组件（可用 -DDBPOOL_BUILD_SQLITE=OFF 显式关闭）")
    endif()
endif()

if(DBPOOL_BUILD_POSTGRESQL)
    find_package(PostgreSQL QUIET)
    if(PostgreSQL_FOUND)
        set(DBPOOL_HAS_POSTGRESQL ON)
    else()
        message(STATUS "未找到 PostgreSQL 客户端(libpq)，跳过 PostgreSQL 适配组件（可用 -DDBPOOL_BUILD_POSTGRESQL=OFF 显式关闭）")
    endif()
endif()

if(DBPOOL_BUILD_SQLSERVER)
    find_package(ODBC QUIET)
    if(ODBC_FOUND)
        set(DBPOOL_HAS_SQLSERVER ON)
    else()
        message(STATUS "未找到 ODBC SDK，跳过 SQL Server 适配组件（可用 -DDBPOOL_BUILD_SQLSERVER=OFF 显式关闭）")
    endif()
endif()

if(DBPOOL_BUILD_SHARED)
    set(_dbpool_library_type "SHARED")
else()
    set(_dbpool_library_type "STATIC")
endif()

# ---------------------------------------------------------------------------
# 安装/导出公共设置
# ---------------------------------------------------------------------------
set(DBPOOL_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/dbpool"
    CACHE STRING "dbpool 核心组件 CMake 配置安装目录")
set(DBPOOL_PACKAGE_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/cmake-packages")
file(MAKE_DIRECTORY "${DBPOOL_PACKAGE_BUILD_DIR}")

function(dbpool_configure_target target output_name export_name)
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME "${output_name}"
        EXPORT_NAME "${export_name}"
        POSITION_INDEPENDENT_CODE ON)
    if(DBPOOL_BUILD_SHARED AND WIN32 AND MSVC)
        set_target_properties(${target} PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    endif()
    target_compile_features(${target} PUBLIC cxx_std_17)
    target_compile_definitions(${target} PRIVATE
        $<$<BOOL:${WIN32}>:WIN32_LEAN_AND_MEAN>
        $<$<BOOL:${WIN32}>:NOMINMAX>)
    if(MSVC)
        target_compile_options(${target} PUBLIC /utf-8)
    endif()
endfunction()

function(dbpool_install_adapter_package package_name targets_file dependency_find)
    set(DBPOOL_ADAPTER_TARGETS_FILE "${targets_file}")
    set(DBPOOL_ADAPTER_DEPENDENCY_FIND "${dependency_find}")
    configure_package_config_file(
        "${DBPOOL_CMAKE_MODULE_DIR}/dbpool-adapter-config.cmake.in"
        "${DBPOOL_PACKAGE_BUILD_DIR}/${package_name}-config.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${package_name}")
    write_basic_package_version_file(
        "${DBPOOL_PACKAGE_BUILD_DIR}/${package_name}-config-version.cmake"
        VERSION "${DBPOOL_VERSION}"
        COMPATIBILITY SameMajorVersion)
    install(FILES
        "${DBPOOL_PACKAGE_BUILD_DIR}/${package_name}-config.cmake"
        "${DBPOOL_PACKAGE_BUILD_DIR}/${package_name}-config-version.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${package_name}")
endfunction()

# ---------------------------------------------------------------------------
# 1. 核心组件：连接池 + 通用连接接口，不依赖任何数据库客户端
# ---------------------------------------------------------------------------
set(DBPOOL_CORE_PUBLIC_HEADERS
    "${DBPOOL_SOURCE_ROOT}/Common/include/Common.h"
    "${DBPOOL_SOURCE_ROOT}/Common/include/Connection.h"
    "${DBPOOL_SOURCE_ROOT}/Common/include/DbPoolBackup.h"
    "${DBPOOL_SOURCE_ROOT}/Common/include/DbPoolSnapshot.h"
    "${DBPOOL_SOURCE_ROOT}/Common/include/DbPoolCache.h"
    "${DBPOOL_SOURCE_ROOT}/Common/include/DbPoolConfig.h"
    "${DBPOOL_SOURCE_ROOT}/Common/include/QueryResult.h"
    "${DBPOOL_SOURCE_ROOT}/Common/include/QueryTable.h"
    "${DBPOOL_SOURCE_ROOT}/source/include/DbPool.h")

add_library(dbpool_core ${_dbpool_library_type}
    "${DBPOOL_SOURCE_ROOT}/Common/source/Connection.cpp"
    "${DBPOOL_SOURCE_ROOT}/Common/source/DbPoolBackupBase.cpp"
    "${DBPOOL_SOURCE_ROOT}/Common/source/DbPoolProcess.cpp"
    "${DBPOOL_SOURCE_ROOT}/Common/source/DbPoolSnapshot.cpp"
    "${DBPOOL_SOURCE_ROOT}/source/include/DbPoolProcess.h"
    "${DBPOOL_SOURCE_ROOT}/source/source/DbPool.cpp"
    "${DBPOOL_SOURCE_ROOT}/source/source/DbPoolBackup.cpp"
    "${DBPOOL_SOURCE_ROOT}/source/source/DbPoolCache.cpp"
    "${DBPOOL_SOURCE_ROOT}/source/source/DbPoolQuerySupport.cpp"
    "${DBPOOL_SOURCE_ROOT}/source/source/DbPoolQuerySupport.h"
    ${DBPOOL_CORE_PUBLIC_HEADERS})
dbpool_configure_target(dbpool_core dbpool_core core)
target_include_directories(dbpool_core
    PUBLIC
        $<BUILD_INTERFACE:${DBPOOL_SOURCE_ROOT}/Common/include>
        $<BUILD_INTERFACE:${DBPOOL_SOURCE_ROOT}/source/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(dbpool_core PUBLIC jyoushitou::Utils Threads::Threads)

install(TARGETS dbpool_core
    EXPORT dbpoolCoreTargets
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(FILES ${DBPOOL_CORE_PUBLIC_HEADERS}
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT dbpoolCoreTargets
    FILE dbpoolTargets.cmake
    NAMESPACE dbpool::
    DESTINATION "${DBPOOL_INSTALL_CMAKEDIR}")
configure_package_config_file(
    "${DBPOOL_CMAKE_MODULE_DIR}/dbpoolConfig.cmake.in"
    "${DBPOOL_PACKAGE_BUILD_DIR}/dbpoolConfig.cmake"
    INSTALL_DESTINATION "${DBPOOL_INSTALL_CMAKEDIR}")
write_basic_package_version_file(
    "${DBPOOL_PACKAGE_BUILD_DIR}/dbpoolConfigVersion.cmake"
    VERSION "${DBPOOL_VERSION}"
    COMPATIBILITY SameMajorVersion)
install(FILES
    "${DBPOOL_PACKAGE_BUILD_DIR}/dbpoolConfig.cmake"
    "${DBPOOL_PACKAGE_BUILD_DIR}/dbpoolConfigVersion.cmake"
    DESTINATION "${DBPOOL_INSTALL_CMAKEDIR}")

# pkg-config 只描述核心连接池组件

if(UNIX)
    set(DBPOOL_PC_PRIVATE_LIBS "-lpthread -lUtils")
    configure_file("${DBPOOL_CMAKE_MODULE_DIR}/dbpool.pc.in"
        "${DBPOOL_PACKAGE_BUILD_DIR}/dbpool.pc" @ONLY)
    install(FILES "${DBPOOL_PACKAGE_BUILD_DIR}/dbpool.pc"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig")
endif()

# ---------------------------------------------------------------------------
# 2. MySQL 适配组件：dbpool-mysql -> dbpool::mysql
# ---------------------------------------------------------------------------
if(DBPOOL_HAS_MYSQL)
    file(GLOB DBPOOL_MYSQL_PUBLIC_HEADERS CONFIGURE_DEPENDS "${DBPOOL_SOURCE_ROOT}/MySQL/include/*.h")
    add_library(dbpool_mysql ${_dbpool_library_type}
    "${DBPOOL_SOURCE_ROOT}/MySQL/source/MySQL_Connection.cpp"
    "${DBPOOL_SOURCE_ROOT}/MySQL/source/MySQL_Backup.cpp"
    "${DBPOOL_SOURCE_ROOT}/MySQL/source/MySQL_Snapshot.cpp"
    "${DBPOOL_SOURCE_ROOT}/MySQL/source/MySQL_Snapshot.h"
    ${DBPOOL_MYSQL_PUBLIC_HEADERS})
    dbpool_configure_target(dbpool_mysql dbpool_mysql mysql)
    target_include_directories(dbpool_mysql
        PUBLIC
            $<BUILD_INTERFACE:${DBPOOL_SOURCE_ROOT}/MySQL/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_link_libraries(dbpool_mysql PUBLIC dbpool_core MySQL::Client)

    install(TARGETS dbpool_mysql
        EXPORT dbpoolMysqlTargets
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(FILES ${DBPOOL_MYSQL_PUBLIC_HEADERS}
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(EXPORT dbpoolMysqlTargets
        FILE dbpool-mysql-targets.cmake
        NAMESPACE dbpool::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/dbpool-mysql")
    install(FILES "${DBPOOL_CMAKE_MODULE_DIR}/FindMySQLClient.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/dbpool-mysql")

    set(_dbpool_mysql_dep_find [=[set(_dbpool_saved_module_path "${CMAKE_MODULE_PATH}")
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}")
find_dependency(MySQLClient)
set(CMAKE_MODULE_PATH "${_dbpool_saved_module_path}")
unset(_dbpool_saved_module_path)]=])
    dbpool_install_adapter_package(dbpool-mysql dbpool-mysql-targets.cmake "${_dbpool_mysql_dep_find}")
endif()

# ---------------------------------------------------------------------------
# 3. SQLite 适配组件：dbpool-sqlite -> dbpool::sqlite
# ---------------------------------------------------------------------------
if(DBPOOL_HAS_SQLITE)
    file(GLOB DBPOOL_SQLITE_PUBLIC_HEADERS CONFIGURE_DEPENDS "${DBPOOL_SOURCE_ROOT}/SQLite/include/*.h")
    add_library(dbpool_sqlite ${_dbpool_library_type}
        "${DBPOOL_SOURCE_ROOT}/SQLite/source/SQLite_Connection.cpp"
        "${DBPOOL_SOURCE_ROOT}/SQLite/source/SQLite_Backup.cpp"
        "${DBPOOL_SOURCE_ROOT}/SQLite/source/SQLite_Snapshot.cpp"
        "${DBPOOL_SOURCE_ROOT}/SQLite/source/SQLite_Snapshot.h"
        ${DBPOOL_SQLITE_PUBLIC_HEADERS})
    dbpool_configure_target(dbpool_sqlite dbpool_sqlite sqlite)
    target_include_directories(dbpool_sqlite
        PUBLIC
            $<BUILD_INTERFACE:${DBPOOL_SOURCE_ROOT}/SQLite/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_link_libraries(dbpool_sqlite PUBLIC dbpool_core unofficial::sqlite3::sqlite3)

    install(TARGETS dbpool_sqlite
        EXPORT dbpoolSqliteTargets
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(FILES ${DBPOOL_SQLITE_PUBLIC_HEADERS}
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(EXPORT dbpoolSqliteTargets
        FILE dbpool-sqlite-targets.cmake
        NAMESPACE dbpool::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/dbpool-sqlite")

    dbpool_install_adapter_package(dbpool-sqlite dbpool-sqlite-targets.cmake [=[find_dependency(unofficial-sqlite3 CONFIG)]=])
endif()

# ---------------------------------------------------------------------------
# 4. PostgreSQL 适配组件：dbpool-postgresql -> dbpool::postgresql
# ---------------------------------------------------------------------------
if(DBPOOL_HAS_POSTGRESQL)
    file(GLOB DBPOOL_POSTGRESQL_PUBLIC_HEADERS CONFIGURE_DEPENDS "${DBPOOL_SOURCE_ROOT}/PostgreSQL/include/*.h")
    add_library(dbpool_postgresql ${_dbpool_library_type}
        "${DBPOOL_SOURCE_ROOT}/PostgreSQL/source/PostgreSQL_Connection.cpp"
        "${DBPOOL_SOURCE_ROOT}/PostgreSQL/source/PostgreSQL_Backup.cpp"
        "${DBPOOL_SOURCE_ROOT}/PostgreSQL/source/PostgreSQL_Snapshot.cpp"
        "${DBPOOL_SOURCE_ROOT}/PostgreSQL/source/PostgreSQL_Snapshot.h"
        ${DBPOOL_POSTGRESQL_PUBLIC_HEADERS})
    dbpool_configure_target(dbpool_postgresql dbpool_postgresql postgresql)
    target_include_directories(dbpool_postgresql
        PUBLIC
            $<BUILD_INTERFACE:${DBPOOL_SOURCE_ROOT}/PostgreSQL/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_link_libraries(dbpool_postgresql PUBLIC dbpool_core PostgreSQL::PostgreSQL)

    install(TARGETS dbpool_postgresql
        EXPORT dbpoolPostgresqlTargets
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(FILES ${DBPOOL_POSTGRESQL_PUBLIC_HEADERS}
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(EXPORT dbpoolPostgresqlTargets
        FILE dbpool-postgresql-targets.cmake
        NAMESPACE dbpool::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/dbpool-postgresql")

    dbpool_install_adapter_package(dbpool-postgresql dbpool-postgresql-targets.cmake [=[find_dependency(PostgreSQL)]=])
endif()

# ---------------------------------------------------------------------------
# 5. SQL Server 适配组件：dbpool-sqlserver -> dbpool::sqlserver
# ---------------------------------------------------------------------------
if(DBPOOL_HAS_SQLSERVER)
    file(GLOB DBPOOL_SQLSERVER_PUBLIC_HEADERS CONFIGURE_DEPENDS "${DBPOOL_SOURCE_ROOT}/SQLServer/include/*.h")
    add_library(dbpool_sqlserver ${_dbpool_library_type}
        "${DBPOOL_SOURCE_ROOT}/SQLServer/source/SQLServer_Connection.cpp"
        "${DBPOOL_SOURCE_ROOT}/SQLServer/source/SQLServer_Backup.cpp"
        "${DBPOOL_SOURCE_ROOT}/SQLServer/source/SQLServer_Snapshot.cpp"
        "${DBPOOL_SOURCE_ROOT}/SQLServer/source/SQLServer_Snapshot.h"
        ${DBPOOL_SQLSERVER_PUBLIC_HEADERS})
    dbpool_configure_target(dbpool_sqlserver dbpool_sqlserver sqlserver)
    target_include_directories(dbpool_sqlserver
        PUBLIC
            $<BUILD_INTERFACE:${DBPOOL_SOURCE_ROOT}/SQLServer/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_link_libraries(dbpool_sqlserver PUBLIC dbpool_core ODBC::ODBC)

    install(TARGETS dbpool_sqlserver
        EXPORT dbpoolSqlserverTargets
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(FILES ${DBPOOL_SQLSERVER_PUBLIC_HEADERS}
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(EXPORT dbpoolSqlserverTargets
        FILE dbpool-sqlserver-targets.cmake
        NAMESPACE dbpool::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/dbpool-sqlserver")

    dbpool_install_adapter_package(dbpool-sqlserver dbpool-sqlserver-targets.cmake [=[find_dependency(ODBC)]=])
endif()

# ---------------------------------------------------------------------------
# 摘要
# ---------------------------------------------------------------------------
message(STATUS "")
message(STATUS "  dbpool ${DBPOOL_VERSION} (${_dbpool_library_type})")
message(STATUS "    核心组件 : dbpool::core（无数据库客户端依赖）")
message(STATUS "    适配组件 : MySQL=${DBPOOL_HAS_MYSQL} SQLite=${DBPOOL_HAS_SQLITE} PostgreSQL=${DBPOOL_HAS_POSTGRESQL} SQLServer=${DBPOOL_HAS_SQLSERVER}")
message(STATUS "    安装后   : find_package(dbpool CONFIG REQUIRED) -> dbpool::core")
message(STATUS "               find_package(dbpool-<适配名> CONFIG REQUIRED) -> dbpool::<适配名>")
message(STATUS "")
