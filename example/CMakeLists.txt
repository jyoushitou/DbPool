# ============================================================================
# example/CMakeLists.txt —— 演示程序 + 冒烟测试（统一放在 example/ 目录）
#   dbpool_demo              独立演示程序（DBPOOL_BUILD_EXAMPLE）
#   dbpool_smoke             公共层 / MySQL 兼容接口（DBPOOL_BUILD_TESTS）
#   dbpool_sqlite_smoke      SQLite 单连接真实读写（DBPOOL_BUILD_TESTS + DBPOOL_HAS_SQLITE）
#   dbpool_postgresql_smoke  PostgreSQL 单连接链接与未连接状态（DBPOOL_BUILD_TESTS + DBPOOL_HAS_POSTGRESQL）
#   dbpool_pool_smoke        DbPool 通用连接池（DBPOOL_BUILD_TESTS + DBPOOL_HAS_SQLITE）
#   dbpool_sqlserver_smoke   SQL Server ODBC 单连接（DBPOOL_BUILD_TESTS + DBPOOL_HAS_SQLSERVER）
# ============================================================================

# 运行期把依赖 DLL 放到 exe 旁边
function(dbpool_copy_runtime target)
    if(WIN32)
        set(_runtime_files
            "$<TARGET_FILE:dbpool>"
            "$<TARGET_FILE:jyoushitou::Utils>")
        if(DBPOOL_HAS_SQLITE)
            list(APPEND _runtime_files "$<TARGET_FILE:unofficial::sqlite3::sqlite3>")
        endif()
        if(DBPOOL_HAS_POSTGRESQL)
            list(APPEND _runtime_files "$<TARGET_FILE:PostgreSQL::PostgreSQL>")
        endif()
        if(MySQLClient_RUNTIME_DLL)
            list(APPEND _runtime_files "${MySQLClient_RUNTIME_DLL}")
        endif()

        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                ${_runtime_files} "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()

if(DBPOOL_BUILD_EXAMPLE)
    add_executable(dbpool_demo main.cpp)
    target_link_libraries(dbpool_demo PRIVATE dbpool)
    dbpool_copy_runtime(dbpool_demo)
endif()

if(DBPOOL_BUILD_TESTS)
    # 公共层 / MySQL 兼容接口（不连库）
    add_executable(dbpool_smoke smoke.cpp)
    target_link_libraries(dbpool_smoke PRIVATE dbpool)
    dbpool_copy_runtime(dbpool_smoke)
    add_test(NAME dbpool_smoke COMMAND dbpool_smoke)

    # SQLite：使用临时文件真实建表、插入、查询、Ping、断开与重连
    if(DBPOOL_HAS_SQLITE)
        add_executable(dbpool_sqlite_smoke sqlite_smoke.cpp)
        target_link_libraries(dbpool_sqlite_smoke PRIVATE dbpool)
        dbpool_copy_runtime(dbpool_sqlite_smoke)
        add_test(NAME dbpool_sqlite_smoke COMMAND dbpool_sqlite_smoke)

        add_executable(dbpool_pool_smoke dbpool_smoke.cpp)
        target_link_libraries(dbpool_pool_smoke PRIVATE dbpool)
        dbpool_copy_runtime(dbpool_pool_smoke)
        add_test(NAME dbpool_pool_smoke COMMAND dbpool_pool_smoke)
    endif()

    # PostgreSQL：验证连接类可链接，以及未连接状态的 Ping / Query 行为
    if(DBPOOL_HAS_POSTGRESQL)
        add_executable(dbpool_postgresql_smoke postgresql_smoke.cpp)
        target_link_libraries(dbpool_postgresql_smoke PRIVATE dbpool)
        dbpool_copy_runtime(dbpool_postgresql_smoke)
        add_test(NAME dbpool_postgresql_smoke COMMAND dbpool_postgresql_smoke)
    endif()

    if(DBPOOL_HAS_SQLSERVER)
        add_executable(dbpool_sqlserver_smoke sqlserver_smoke.cpp)
        target_link_libraries(dbpool_sqlserver_smoke PRIVATE dbpool)
        dbpool_copy_runtime(dbpool_sqlserver_smoke)
        add_test(NAME dbpool_sqlserver_smoke COMMAND dbpool_sqlserver_smoke)
    endif()
endif()
