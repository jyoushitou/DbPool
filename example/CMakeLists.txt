# ============================================================================
# example/CMakeLists.txt —— 演示程序 + 冒烟测试（统一放在 example/ 目录）
#   dbpool_demo              独立演示程序（DBPOOL_BUILD_EXAMPLE + dbpool_mysql）
#   dbpool_smoke             MySQL 适配组件 + 通用连接池（DBPOOL_BUILD_TESTS + dbpool_mysql）
#   dbpool_sqlite_smoke      SQLite 单连接真实读写（DBPOOL_BUILD_TESTS + dbpool_sqlite）
#   dbpool_pool_smoke        DbPool 通用连接池（DBPOOL_BUILD_TESTS + dbpool_sqlite）
#   dbpool_postgresql_smoke  PostgreSQL 单连接链接与未连接状态（DBPOOL_BUILD_TESTS + dbpool_postgresql）
#   dbpool_sqlserver_smoke   SQL Server ODBC 单连接（DBPOOL_BUILD_TESTS + dbpool_sqlserver）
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
    if(TARGET dbpool_mysql)
        # MySQL 适配组件 + 通用连接池（不连库）
        add_executable(dbpool_smoke smoke.cpp)
        target_link_libraries(dbpool_smoke PRIVATE dbpool_mysql)
        dbpool_copy_runtime(dbpool_smoke)
        add_test(NAME dbpool_smoke COMMAND dbpool_smoke)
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
    endif()

    if(TARGET dbpool_postgresql)
        # PostgreSQL：验证连接类可链接，以及未连接状态的 Ping / Query 行为
        add_executable(dbpool_postgresql_smoke postgresql_smoke.cpp)
        target_link_libraries(dbpool_postgresql_smoke PRIVATE dbpool_postgresql)
        dbpool_copy_runtime(dbpool_postgresql_smoke)
        add_test(NAME dbpool_postgresql_smoke COMMAND dbpool_postgresql_smoke)
    endif()

    if(TARGET dbpool_sqlserver)
        add_executable(dbpool_sqlserver_smoke sqlserver_smoke.cpp)
        target_link_libraries(dbpool_sqlserver_smoke PRIVATE dbpool_sqlserver)
        dbpool_copy_runtime(dbpool_sqlserver_smoke)
        add_test(NAME dbpool_sqlserver_smoke COMMAND dbpool_sqlserver_smoke)
    endif()
endif()
