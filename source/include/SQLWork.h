// MySQL Work
#pragma once

// 官方库
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

// 工具类
#include "Utils.h"

// 消息端
#include "NetServer.h"

#include "Common.pb.h"
#include "MySQL.pb.h"
#include "User.pb.h"

// 通用连接池
#include "DbPool.h"

// MySQL专属
#include "MySQL_Connection.h"
#include "ThreadPool.h"

namespace Sql
{
    /// @brief RPC 服务的 MySQL 任务回调：入参是从通用连接池借出的 MySQL 连接
    using MySQLTask = std::function<std::string(MySQL::Connection*)>;
}

//===变量===

// 通讯

// 配置中心服务ID，后续替换为真正的校验
constexpr int ConfigServiceID = static_cast<int>(Utils::ServiceID::ConfigCenter);

// 全局服务器指针，供信号处理函数使用
inline std::shared_ptr<Net::Server::Server> server_ptr;

//===全局指针===

// 全局通用连接池（连接由 MySQL 适配组件通过工厂创建）
inline std::unique_ptr<Sql::DbPool> pool = nullptr;

// 线程池指针
inline std::unique_ptr<ThreadPool::ThreadPool> threadpool = nullptr;

// 配置全局变量（TODO后期从配置中心获取）

// ip
inline std::string ip = "";
// 端口
inline uint32_t sql_port = 0;
// 用户
inline std::string user = "";
// 密码
inline std::string password = "";
// 目标的数据库
inline std::string db = "";
// 初始的连接量
inline uint32_t InitSize = 0;
// 最大的连接量
inline uint32_t MaxSize = 0;
// 最大时间
inline uint32_t TimeMax = 0;
// 断连时间
inline uint32_t TimeOut = 0;
// 等待连接队列数
inline size_t Wait_Queue_Max = 10;

// 线程池线程数
inline uint32_t ThreadPoolSize = 0;

// MySQL初始化判断
inline std::atomic<bool> InitMySQL(false);

// 函数

// 通讯

// 服务器启动函数
void RunServer(int port = 60908);

// 收到一条客户端消息（新 Net 库的回调，在 IO 线程中执行）
void HandleMessage(const std::shared_ptr<Net::Server::Session>& session, const unsigned long long& msg_id,
                   const std::string& msg);

// 校验配置中心传来的参数
bool CheckConfigMessage(const sql::sql_node& node);

//===MySQL===

// 启动MySQL
void StartMySQL();

// 分发任务
// TODO以后要构建
Sql::MySQLTask BuildMySQLTask(const int& type, const std::string& msg);

// 构建回复文本
std::string recv_select(int type, const Sql::QueryResult& result);

// 将MySQL打包成任务
void MySQLWork(std::shared_ptr<Net::Server::Session> session, unsigned long long msg_id, int node_type,
               const std::string& request_data);

// 执行任务
void RunTaskAndReply(Sql::MySQLTask task, std::shared_ptr<Sql::MySQL::Connection> conn,
                     std::shared_ptr<Net::Server::Session> session,
                     unsigned long long msg_id);
// 停止工作
void ShutDownMySQL();

// 线程池和连接池初始化
void Start();
