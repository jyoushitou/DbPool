# ============================================================================
# ports/jyoushitou-dbpool/portfile.cmake —— jyoushitou-dbpool 的 vcpkg 覆盖端口
#
# jyoushitou-dbpool 安装为 1 + n 个 CMake 组件：
#   · dbpool              核心连接池（永久安装，不依赖任何数据库客户端）
#   · dbpool-mysql        feature: mysql
#   · dbpool-sqlite       feature: sqlite
#   · dbpool-postgresql   feature: postgresql
#   · dbpool-sqlserver    feature: sqlserver
#
# 本地安装（可直接使用当前工作区源码，未提交也能装）：
#   vcpkg install "jyoushitou-dbpool[mysql]:x64-windows" --overlay-ports=<本仓库>/ports --overlay-ports=<Utils仓库>/ports
#
# 其他工程引用：
#   vcpkg.json  ->  "dependencies": [ { "name": "jyoushitou-dbpool", "features": ["mysql"] } ]
#   CMakeLists  ->  find_package(dbpool CONFIG REQUIRED)
#                   find_package(dbpool-mysql CONFIG REQUIRED)
#                   target_link_libraries(app PRIVATE dbpool::mysql)
#
# 若要发布到自己的注册表，请把下面的“本地源码”分支删掉，改为
# vcpkg_from_git/vcpkg_from_github 并固定 REF（当前占位为仓库提交号）。
# ============================================================================
set(_local_source "${CURRENT_PORT_DIR}/../..")

if(EXISTS "${_local_source}/Common/include/Connection.h")
    # 覆盖端口调试：直接使用本仓库工作区
    set(SOURCE_PATH "${_local_source}")
    message(STATUS "jyoushitou-dbpool: 使用本地源码目录 ${SOURCE_PATH}")
else()
    vcpkg_from_git(
        OUT_SOURCE_PATH SOURCE_PATH
        URL https://github.com/jyoushitou/cpp_MySQL.git
        REF 5217d8770b0b0f5b1c0b8ad2e4b4e0b3f7e0a000 # TODO: 发布时改成真实提交号
    )
endif()

string(COMPARE EQUAL "${VCPKG_LIBRARY_LINKAGE}" "dynamic" _dbpool_shared)
if(_dbpool_shared)
    set(_dbpool_shared ON)
else()
    set(_dbpool_shared OFF)
endif()

# 只有显式启用的 feature 才会去查找对应数据库客户端
foreach(_dbpool_adapter IN ITEMS mysql sqlite postgresql sqlserver)
    if(_dbpool_adapter IN_LIST FEATURES)
        set(_dbpool_build_${_dbpool_adapter} ON)
    else()
        set(_dbpool_build_${_dbpool_adapter} OFF)
    endif()
endforeach()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DDBPOOL_BUILD_SHARED=${_dbpool_shared}
        -DDBPOOL_BUILD_TESTS=OFF
        -DDBPOOL_BUILD_EXAMPLE=OFF
        -DDBPOOL_BUILD_MYSQL_SERVICE=OFF
        -DDBPOOL_BUILD_MYSQL=${_dbpool_build_mysql}
        -DDBPOOL_BUILD_SQLITE=${_dbpool_build_sqlite}
        -DDBPOOL_BUILD_POSTGRESQL=${_dbpool_build_postgresql}
        -DDBPOOL_BUILD_SQLSERVER=${_dbpool_build_sqlserver})

vcpkg_cmake_install()

# 各适配组件配置：lib/cmake/dbpool-<库> -> share/dbpool-<库>
# 先保留 lib/cmake 父目录，最后由核心组件的 fixup 统一清理，避免删掉尚未搬迁的适配组件配置。
if(_dbpool_build_mysql)
    vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/dbpool-mysql PACKAGE_NAME dbpool-mysql
        DO_NOT_DELETE_PARENT_CONFIG_PATH)
endif()
if(_dbpool_build_sqlite)
    vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/dbpool-sqlite PACKAGE_NAME dbpool-sqlite
        DO_NOT_DELETE_PARENT_CONFIG_PATH)
endif()
if(_dbpool_build_postgresql)
    vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/dbpool-postgresql PACKAGE_NAME dbpool-postgresql
        DO_NOT_DELETE_PARENT_CONFIG_PATH)
endif()
if(_dbpool_build_sqlserver)
    vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/dbpool-sqlserver PACKAGE_NAME dbpool-sqlserver
        DO_NOT_DELETE_PARENT_CONFIG_PATH)
endif()

# 核心组件配置：lib/cmake/dbpool -> share/dbpool；此时父目录下只剩它，fixup 会一并清理空的 lib/cmake
# 注意：CMake 组件名仍是 dbpool，不能让它跟随 vcpkg 端口名 jyoushitou-dbpool
vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/dbpool PACKAGE_NAME dbpool)

vcpkg_copy_pdbs()

file(REMOVE_RECURSE
    "${CURRENT_PACKAGES_DIR}/debug/include"
    "${CURRENT_PACKAGES_DIR}/debug/share")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage"
    DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
