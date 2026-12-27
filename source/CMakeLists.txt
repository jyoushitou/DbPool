# ============================================================================
# source/CMakeLists.txt —— MySQL RPC 微服务（可选目标）
#
# 依赖：
#   · 本仓库的 dbpool 组件
#   · vcpkg：jyoushitou-utils（日志 / 退出）、jyoushitou-commonnet（TCP 服务端）、
#            protobuf（协议代码生成与运行时）
#   · 仓库外：ThreadPool 头文件、.proto 协议源文件（定位失败时可用缓存变量显式指定）
#
# 打开方式：cmake -B build -DDBPOOL_BUILD_MYSQL_SERVICE=ON
# ============================================================================
cmake_minimum_required(VERSION 3.20)

# 单独在本目录配置时（cd source && cmake -B build）充当顶层工程
if(NOT CMAKE_PROJECT_NAME)
    if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VCPKG_ROOT})
        file(TO_CMAKE_PATH "$ENV{VCPKG_ROOT}" _vcpkg_root)
        if(EXISTS "${_vcpkg_root}/scripts/buildsystems/vcpkg.cmake")
            set(CMAKE_TOOLCHAIN_FILE "${_vcpkg_root}/scripts/buildsystems/vcpkg.cmake"
                CACHE FILEPATH "vcpkg toolchain file")
        endif()
    endif()

    project(SQL VERSION 1.0.0 LANGUAGES CXX)

    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../cmake")

# ---------------------------------------------------------------------------
# 前置检查：仓库外公共目录
#   · ThreadPool（新版本是纯头文件）：<Common_CPP>/ThreadPool/include/ThreadPool.h
#   · proto 源文件：<WebServer>/proto/source/{Common,MySQL,User}.proto
# Utils 和 Net 不再从源码树编译，统一使用 vcpkg 中安装的包。
# ---------------------------------------------------------------------------
set(DBPOOL_COMMON_DIR "" CACHE PATH
    "公共组件仓库目录（其中包含 ThreadPool/include/ThreadPool.h；留空自动查找）")
set(DBPOOL_PROTO_SOURCE_DIR "" CACHE PATH
    "协议 .proto 源文件目录（其中包含 Common.proto / MySQL.proto / User.proto；留空自动查找）")

set(_common_dir "${DBPOOL_COMMON_DIR}")
if(NOT _common_dir)
    foreach(_candidate
        "${CMAKE_CURRENT_SOURCE_DIR}/../.."
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../Common_CPP"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../Common_CPP"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../common/cpp")
        if(EXISTS "${_candidate}/ThreadPool/include/ThreadPool.h")
            set(_common_dir "${_candidate}")
            break()
        endif()
    endforeach()
endif()
if(NOT _common_dir OR NOT EXISTS "${_common_dir}/ThreadPool/include/ThreadPool.h")
    message(FATAL_ERROR
        "找不到新版 ThreadPool 头文件（ThreadPool/include/ThreadPool.h）。\n"
        "已检查：${DBPOOL_COMMON_DIR}\n"
        "          ${CMAKE_CURRENT_SOURCE_DIR}/../..\n"
        "          ${CMAKE_CURRENT_SOURCE_DIR}/../../../Common_CPP\n"
        "          ${CMAKE_CURRENT_SOURCE_DIR}/../../Common_CPP\n"
        "          ${CMAKE_CURRENT_SOURCE_DIR}/../../common/cpp\n"
        "请用 -DDBPOOL_COMMON_DIR=<公共组件仓库路径> 指定。")
endif()

set(_proto_source_dir "${DBPOOL_PROTO_SOURCE_DIR}")
if(NOT _proto_source_dir)
    foreach(_candidate
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../WebServer/proto/source"
        "${_common_dir}/../WebServer/proto/source"
        "${_common_dir}/../proto/source"
        "${_common_dir}/proto/source")
        if(EXISTS "${_candidate}/Common.proto" AND EXISTS "${_candidate}/MySQL.proto" AND
           EXISTS "${_candidate}/User.proto")
            set(_proto_source_dir "${_candidate}")
            break()
        endif()
    endforeach()
endif()
if(NOT _proto_source_dir OR NOT EXISTS "${_proto_source_dir}/Common.proto" OR
   NOT EXISTS "${_proto_source_dir}/MySQL.proto" OR NOT EXISTS "${_proto_source_dir}/User.proto")
    message(FATAL_ERROR
        "找不到协议源文件 Common.proto / MySQL.proto / User.proto。\n"
        "已检查：${DBPOOL_PROTO_SOURCE_DIR}\n"
        "          ${CMAKE_CURRENT_SOURCE_DIR}/../../../WebServer/proto/source\n"
        "          ${_common_dir}/../WebServer/proto/source\n"
        "请用 -DDBPOOL_PROTO_SOURCE_DIR=<proto/source 目录> 指定。")
endif()

# ---------------------------------------------------------------------------
# 依赖：vcpkg 中的最新组件
# ---------------------------------------------------------------------------
find_package(jyoushitou-utils CONFIG REQUIRED)
find_package(jyoushitou-commonnet CONFIG REQUIRED)
find_package(Protobuf CONFIG REQUIRED)
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# dbpool 库目标由根目录 CMakeLists.txt 创建；现在只支持从仓库根目录整体配置
# ---------------------------------------------------------------------------
if(NOT TARGET dbpool)
    message(FATAL_ERROR
        "找不到 dbpool 目标：请从仓库根目录配置，并加 -DDBPOOL_BUILD_MYSQL_SERVICE=ON。")
endif()

# 单独配置时组件在本目录作用域之外，需要在这里重新找一次
find_package(MySQLClient REQUIRED)

# ---------------------------------------------------------------------------
# 协议代码：按当前 vcpkg 的 protoc / 运行时版本从 .proto 重新生成
#
# 旧 Common_CPP/include 下的 .pb.* 是 protobuf 6.33.4 生成的，和 vcpkg 当前的
# protobuf 7.x 有硬版本校验；因此不能直接复用，也不能把旧 Common_CPP/include
# 整个加进头文件路径（那里还有旧版 Utils.h / NetServer.h）。
# ---------------------------------------------------------------------------
set(DBPOOL_PROTO_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${DBPOOL_PROTO_GEN_DIR}")

set(_dbpool_proto_files
    "${_proto_source_dir}/Common.proto"
    "${_proto_source_dir}/MySQL.proto"
    "${_proto_source_dir}/User.proto")
set(_dbpool_proto_headers
    "${DBPOOL_PROTO_GEN_DIR}/Common.pb.h"
    "${DBPOOL_PROTO_GEN_DIR}/MySQL.pb.h"
    "${DBPOOL_PROTO_GEN_DIR}/User.pb.h")
set(_dbpool_proto_sources
    "${DBPOOL_PROTO_GEN_DIR}/Common.pb.cc"
    "${DBPOOL_PROTO_GEN_DIR}/MySQL.pb.cc"
    "${DBPOOL_PROTO_GEN_DIR}/User.pb.cc")

add_custom_command(
    OUTPUT ${_dbpool_proto_headers} ${_dbpool_proto_sources}
    COMMAND "$<TARGET_FILE:protobuf::protoc>"
        "--proto_path=${_proto_source_dir}"
        "--cpp_out=${DBPOOL_PROTO_GEN_DIR}"
        Common.proto MySQL.proto User.proto
    DEPENDS ${_dbpool_proto_files} protobuf::protoc
    COMMENT "生成 RPC 协议代码（Common / MySQL / User）"
    VERBATIM)

add_library(dbpool_protos STATIC ${_dbpool_proto_headers} ${_dbpool_proto_sources})
target_include_directories(dbpool_protos PUBLIC "${DBPOOL_PROTO_GEN_DIR}")
target_link_libraries(dbpool_protos PUBLIC protobuf::libprotobuf)
if(MSVC)
    target_compile_options(dbpool_protos PRIVATE /utf-8)
endif()

# ---------------------------------------------------------------------------
# 服务可执行文件
# ---------------------------------------------------------------------------
add_executable(dbpool_mysql_service
    main.cpp
    body/SQLWork.cpp)

target_include_directories(dbpool_mysql_service PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${_common_dir}/ThreadPool/include")

target_link_libraries(dbpool_mysql_service PRIVATE
    dbpool
    dbpool_protos
    jyoushitou::Utils
    jyoushitou::Net::Server
    Threads::Threads)

# 避免 winsock.h 与 winsock2.h 冲突，以及 min/max 宏干扰
if(WIN32)
    target_compile_definitions(dbpool_mysql_service PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

# MSVC 按 UTF-8 解析源码，解决 C4819（中文注释/字符串）
if(MSVC)
    target_compile_options(dbpool_mysql_service PRIVATE /utf-8)
endif()

# ---------------------------------------------------------------------------
# 部署运行时 DLL（dbpool / Utils / MySQL 客户端）；protobuf 等由 vcpkg applocal 自动处理
# ---------------------------------------------------------------------------
if(WIN32)
    set(_dbpool_service_dlls "$<TARGET_FILE:jyoushitou::Utils>")
    if(DBPOOL_BUILD_SHARED)
        list(APPEND _dbpool_service_dlls "$<TARGET_FILE:dbpool>")
    endif()
    if(MySQLClient_RUNTIME_DLL AND EXISTS "${MySQLClient_RUNTIME_DLL}")
        list(APPEND _dbpool_service_dlls "${MySQLClient_RUNTIME_DLL}")
    else()
        message(STATUS "未找到 libmysql.dll，运行时请手动部署（详见 README）")
    endif()
    if(TARGET unofficial::sqlite3::sqlite3)
        list(APPEND _dbpool_service_dlls "$<TARGET_FILE:unofficial::sqlite3::sqlite3>")
    endif()
    if(TARGET PostgreSQL::PostgreSQL)
        list(APPEND _dbpool_service_dlls "$<TARGET_FILE:PostgreSQL::PostgreSQL>")
    endif()

    add_custom_command(TARGET dbpool_mysql_service POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            ${_dbpool_service_dlls} "$<TARGET_FILE_DIR:dbpool_mysql_service>"
        COMMENT "复制服务运行时 DLL"
        VERBATIM)
endif()
