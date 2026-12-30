# ============================================================================
# example/CMakeLists.txt —— 演示程序 + 冒烟测试（统一放在 example/ 目录）
#   dbpool_demo              独立演示程序（DBPOOL_BUILD_EXAMPLE + dbpool_mysql）
#   dbpool_smoke             MySQL 适配组件 + 通用连接池（DBPOOL_BUILD_TESTS + dbpool_mysql）
#   dbpool_mysql_backup_smoke MySQL 备份组件（mysqldump 调用、失败清理与保留策略）
#   dbpool_mysql_snapshot_cross_smoke SQLite <-> MySQL 跨引擎快照（可选真实 MySQL 环境）
#   dbpool_sqlite_smoke      SQLite 单连接真实读写（DBPOOL_BUILD_TESTS + dbpool_sqlite）
#   dbpool_sqlite_backup_smoke 通用备份接口的 SQLite 实现与组件替换（DBPOOL_BUILD_TESTS + dbpool_sqlite）
#   dbpool_sqlite_snapshot_smoke SQLite 整库快照、约束/对象复制、保留与双模式（DBPOOL_BUILD_TESTS + dbpool_sqlite）
#   dbpool_pool_smoke        DbPool 通用连接池（DBPOOL_BUILD_TESTS + dbpool_sqlite）
#   dbpool_cache_smoke       连接池统一缓存与热点表统计（DBPOOL_BUILD_TESTS + dbpool_sqlite）
#   dbpool_backup_unavailable_smoke 未注册备份组件抛异常、自定义组件注册与清除（仅 dbpool_core）
#   dbpool_postgresql_smoke  PostgreSQL 单连接链接与未连接状态（DBPOOL_BUILD_TESTS + dbpool_postgresql）
#   dbpool_postgresql_backup_smoke PostgreSQL 备份组件（pg_dump 调用、命名、失败清理与保留策略）
#   dbpool_postgresql_snapshot_cross_smoke SQLite <-> PostgreSQL 跨引擎快照（可选真实 PostgreSQL 环境）
#   dbpool_sqlserver_smoke   SQL Server ODBC 单连接（DBPOOL_BUILD_TESTS + dbpool_sqlserver）
#   dbpool_sqlserver_backup_smoke SQL Server 备份注册、SQL 生成与逻辑备份脚本（不需要真实服务器）
# ============================================================================

# 运行期把依赖 DLL 放到 exe 旁边
function(dbpool_copy_runtime target)
    if(WIN32)
        set(_runtime_files "$<TARGET_FILE:jyoushitou::Utils>")
        foreach(_dbpool_runtime_target IN ITEMS
            dbpool_core
            dbpool_mysql
            dbpool_sqlite
            dbpool_postgresql
            dbpool_sqlserver)
            if(TARGET ${_dbpool_runtime_target})
                list(APPEND _runtime_files "$<TARGET_FILE:${_dbpool_runtime_target}>")
            endif()
        endforeach()
        if(TARGET unofficial::sqlite3::sqlite3)
            list(APPEND _runtime_files "$<TARGET_FILE:unofficial::sqlite3::sqlite3>")
        endif()
        if(TARGET PostgreSQL::PostgreSQL)
            list(APPEND _runtime_files "$<TARGET_FILE:PostgreSQL::PostgreSQL>")
        endif()
        if(MySQLClient_RUNTIME_DLL AND EXISTS "${MySQLClient_RUNTIME_DLL}")
            list(APPEND _runtime_files "${MySQLClient_RUNTIME_DLL}")
        endif()

        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                ${_runtime_files} "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()

if(DBPOOL_BUILD_EXAMPLE AND TARGET dbpool_mysql)
    # 演示程序只使用 MySQL 适配组件
    add_executable(dbpool_demo main.cpp)
    target_link_libraries(dbpool_demo PRIVATE dbpool_mysql)
    dbpool_copy_runtime(dbpool_demo)
endif()

if(DBPOOL_BUILD_TESTS)
    # 仅链接核心：未注册备份组件时启动备份必须抛异常，并可注册/清除自定义组件
    add_executable(dbpool_backup_unavailable_smoke backup_unavailable_smoke.cpp)
    target_link_libraries(dbpool_backup_unavailable_smoke PRIVATE dbpool_core)
    dbpool_copy_runtime(dbpool_backup_unavailable_smoke)
    add_test(NAME dbpool_backup_unavailable_smoke COMMAND dbpool_backup_unavailable_smoke)

    if(TARGET dbpool_mysql)
        # MySQL 适配组件 + 通用连接池（不连库）
        add_executable(dbpool_smoke smoke.cpp)
        target_link_libraries(dbpool_smoke PRIVATE dbpool_mysql)
        dbpool_copy_runtime(dbpool_smoke)
        add_test(NAME dbpool_smoke COMMAND dbpool_smoke)

        # MySQL 备份组件：使用可控的 fake mysqldump 验证调用、文件命名、失败清理与保留策略
        add_executable(dbpool_fake_mysqldump fake_mysqldump.cpp)
        target_compile_features(dbpool_fake_mysqldump PRIVATE cxx_std_17)
        if(MSVC)
            target_compile_options(dbpool_fake_mysqldump PRIVATE /utf-8)
        endif()

        add_executable(dbpool_mysql_backup_smoke mysql_backup_smoke.cpp)
        target_link_libraries(dbpool_mysql_backup_smoke PRIVATE dbpool_mysql)
        add_dependencies(dbpool_mysql_backup_smoke dbpool_fake_mysqldump)
        dbpool_copy_runtime(dbpool_mysql_backup_smoke)
        add_test(NAME dbpool_mysql_backup_smoke
                 COMMAND dbpool_mysql_backup_smoke $<TARGET_FILE:dbpool_fake_mysqldump>)
    endif()

    if(TARGET dbpool_sqlite)
        # SQLite：使用临时文件真实建表、插入、查询、Ping、断开与重连
        add_executable(dbpool_sqlite_smoke sqlite_smoke.cpp)
        target_link_libraries(dbpool_sqlite_smoke PRIVATE dbpool_sqlite)
        dbpool_copy_runtime(dbpool_sqlite_smoke)
        add_test(NAME dbpool_sqlite_smoke COMMAND dbpool_sqlite_smoke)

        # 通用连接池 DbPool（内存 SQLite 连接 + 工厂）
        add_executable(dbpool_pool_smoke dbpool_smoke.cpp)
        target_link_libraries(dbpool_pool_smoke PRIVATE dbpool_sqlite)
        dbpool_copy_runtime(dbpool_pool_smoke)
        add_test(NAME dbpool_pool_smoke COMMAND dbpool_pool_smoke)

        # 通用备份接口：SQLite 实现、默认关闭、定时任务、保留策略、失败状态与组件替换
        add_executable(dbpool_sqlite_backup_smoke sqlite_backup_smoke.cpp)
        target_link_libraries(dbpool_sqlite_backup_smoke PRIVATE dbpool_sqlite)
        dbpool_copy_runtime(dbpool_sqlite_backup_smoke)
        add_test(NAME dbpool_sqlite_backup_smoke COMMAND dbpool_sqlite_backup_smoke)

        # 数据库快照：SQLite -> SQLite 真实建表、复制数据/约束/视图/触发器、保留策略与双模式
        add_executable(dbpool_sqlite_snapshot_smoke sqlite_snapshot_smoke.cpp)
        target_link_libraries(dbpool_sqlite_snapshot_smoke PRIVATE dbpool_sqlite)
        dbpool_copy_runtime(dbpool_sqlite_snapshot_smoke)
        add_test(NAME dbpool_sqlite_snapshot_smoke COMMAND dbpool_sqlite_snapshot_smoke)

        # 连接池热点表主键行缓存：LRU、写穿失效、热点表切换、时间窗与禁用
        add_executable(dbpool_cache_smoke dbpool_cache_smoke.cpp)
        target_link_libraries(dbpool_cache_smoke PRIVATE dbpool_sqlite)
        dbpool_copy_runtime(dbpool_cache_smoke)
        add_test(NAME dbpool_cache_smoke COMMAND dbpool_cache_smoke)

        if(TARGET dbpool_mysql)
            # SQLite <-> MySQL：设置 DBPOOL_SNAPSHOT_MYSQL_REAL_TEST=1 时执行真实跨引擎校验
            add_executable(dbpool_mysql_snapshot_cross_smoke mysql_snapshot_cross_smoke.cpp)
            target_link_libraries(dbpool_mysql_snapshot_cross_smoke PRIVATE dbpool_mysql dbpool_sqlite)
            dbpool_copy_runtime(dbpool_mysql_snapshot_cross_smoke)
            add_test(NAME dbpool_mysql_snapshot_cross_smoke COMMAND dbpool_mysql_snapshot_cross_smoke)
        endif()
    endif()

    if(TARGET dbpool_postgresql)
        # PostgreSQL：验证连接类可链接，以及未连接状态的 Ping / Query 行为
        add_executable(dbpool_postgresql_smoke postgresql_smoke.cpp)
        target_link_libraries(dbpool_postgresql_smoke PRIVATE dbpool_postgresql)
        dbpool_copy_runtime(dbpool_postgresql_smoke)
        add_test(NAME dbpool_postgresql_smoke COMMAND dbpool_postgresql_smoke)

        # PostgreSQL 备份组件：使用可控的 fake pg_dump 验证调用、文件命名、失败清理与保留策略
        add_executable(dbpool_fake_pg_dump fake_pg_dump.cpp)
        target_compile_features(dbpool_fake_pg_dump PRIVATE cxx_std_17)
        if(MSVC)
            target_compile_options(dbpool_fake_pg_dump PRIVATE /utf-8)
        endif()

        add_executable(dbpool_postgresql_backup_smoke postgresql_backup_smoke.cpp)
        target_link_libraries(dbpool_postgresql_backup_smoke PRIVATE dbpool_postgresql)
        add_dependencies(dbpool_postgresql_backup_smoke dbpool_fake_pg_dump)
        dbpool_copy_runtime(dbpool_postgresql_backup_smoke)
        add_test(NAME dbpool_postgresql_backup_smoke
                 COMMAND dbpool_postgresql_backup_smoke $<TARGET_FILE:dbpool_fake_pg_dump>)

        if(TARGET dbpool_sqlite)
            # SQLite <-> PostgreSQL：设置 DBPOOL_SNAPSHOT_POSTGRES_REAL_TEST=1 时执行真实跨引擎校验
            add_executable(dbpool_postgresql_snapshot_cross_smoke postgresql_snapshot_cross_smoke.cpp)
            target_link_libraries(dbpool_postgresql_snapshot_cross_smoke PRIVATE dbpool_postgresql dbpool_sqlite)
            dbpool_copy_runtime(dbpool_postgresql_snapshot_cross_smoke)
            add_test(NAME dbpool_postgresql_snapshot_cross_smoke
                     COMMAND dbpool_postgresql_snapshot_cross_smoke)
        endif()
    endif()

    if(TARGET dbpool_sqlserver)
        add_executable(dbpool_sqlserver_smoke sqlserver_smoke.cpp)
        target_link_libraries(dbpool_sqlserver_smoke PRIVATE dbpool_sqlserver)
        dbpool_copy_runtime(dbpool_sqlserver_smoke)
        add_test(NAME dbpool_sqlserver_smoke COMMAND dbpool_sqlserver_smoke)

        add_executable(dbpool_sqlserver_backup_smoke sqlserver_backup_smoke.cpp)
        target_link_libraries(dbpool_sqlserver_backup_smoke PRIVATE dbpool_sqlserver)
        dbpool_copy_runtime(dbpool_sqlserver_backup_smoke)
        add_test(NAME dbpool_sqlserver_backup_smoke COMMAND dbpool_sqlserver_backup_smoke)
    endif()
endif()
