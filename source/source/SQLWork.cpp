#include "SQLWork.h"
#include "Utils.h"
#include "NetServerIO.h"
#include "ServerFactory.h"

#include <cstdlib>
#include <exception>
#include <utility>
#include <vector>

bool CheckConfigMessage(const sql::sql_node& node)
{
    // 来源是否配置中心
    // TODO后期使用token校验
    if (node.head().serviceid() != ConfigServiceID)
    {
        Utils::Out::Release::outErr("校验失败：来源服务ID不对");
        return false;
    }

    // 字段完整性校验
    sql::sql_init init;
    if (!init.ParseFromString(node.msg()))
    {
        Utils::Out::Release::outErr("校验失败：配置解析不了");
        return false;
    }

    if (init.ip().empty() || init.port() == 0 || init.db().empty())
    {
        Utils::Out::Release::outErr("校验失败：ip/port/db 不完整");
        return false;
    }

    return true;
}

namespace
{
    /// @brief 统一回复，并记录投递失败（真正发送由 Net 库在 IO 线程完成）
    void ReplyTo(const std::shared_ptr<Net::Server::Session>& session, unsigned long long msg_id,
                 const std::string& text)
    {
        if (!session)
        {
            return;
        }

        if (session->reply(msg_id, text) != Utils::ReturnCode::Success)
        {
            Utils::Out::Release::outErr("回复消息失败，msg_id=" + std::to_string(msg_id));
        }
    }
} // namespace

// 处理一条客户端消息（由新 Net 库在 IO 线程回调，回复需主动调用 session->reply）
void HandleMessage(const std::shared_ptr<Net::Server::Session>& session, const unsigned long long& msg_id,
                   const std::string& msg)
{
    if (!session)
    {
        return;
    }

    sql::sql_node node;
    if (!node.ParseFromString(msg))
    {
        Utils::Out::Release::outErr("解析失败，跳过该消息");
        ReplyTo(session, msg_id, "解析错误，请重新发送消息！");
        return;
    }

    if (node.type() == 0)
    {
        Utils::Out::Release::outMsg("收到握手信息！");
        ReplyTo(session, msg_id, "服务器收到握手信息！");
        return;
    }

    // 处理传来的数据类型
    if (node.type() == 1)
    {
        Utils::Out::Release::outMsg("收到配置中心注册/更新，正在判断是否合法");
        if (!CheckConfigMessage(node))
        {
            Utils::Out::Release::outErr("配置校验损坏不通过，已拒绝");
            ReplyTo(session, msg_id, "不要传这些坏的配置>_<喵！");
            return;
        }

        Utils::Out::Release::outMsg("校验通过!正在应用");

        // 解析初始化的
        sql::sql_init init;
        if (!init.ParseFromString(node.msg()))
        {
            Utils::Out::Release::outErr("配置消息解析失败，忽略");
            ReplyTo(session, msg_id, "请重新发送");
            return;
        }

        ShutDownMySQL();

        // 为全局变量赋值
        ip = init.ip();
        sql_port = init.port();
        user = init.user();
        password = init.password();
        db = init.db();
        InitSize = init.initsize();
        MaxSize = init.maxsize();
        TimeMax = init.timemax();
        TimeOut = init.timeout();
        ThreadPoolSize = init.threadpoolsize();
        // 旧配置中心可能不发送第 11 个字段（默认为 0），沿用原来的默认队列上限 10。
        Wait_Queue_Max = init.wait_queue_max() > 0 ? static_cast<size_t>(init.wait_queue_max()) : 10;

        Start();
        ReplyTo(session, msg_id, "配置已更新喵！");
        return;
    }

    // TODO 完成对应的解析
    if (node.type() > 1)
    {
        Utils::Out::Release::outMsg("收到业务请求，type=" + std::to_string(node.type()) + " 消息为：" + msg);

        // 限流检查
        constexpr size_t MaxWorkQueue = 500;
        if (!threadpool || !pool || threadpool->QueueSize() > MaxWorkQueue ||
            pool->WaitQueueSize() >= Wait_Queue_Max)
        { // TODO
            ReplyTo(session, msg_id, "服务器繁忙，请稍后重试");
            return;
        }

        // 在 MySQLWork 内部打包
        MySQLWork(session, msg_id, node.type(), node.msg());
    }
}

// 服务器启动函数
void RunServer(int port)
{
    Utils::Out::Release::outMsg("正在启动通讯端口");

    auto handler = std::make_shared<Net::Server::HandleFunction>(HandleMessage);

    try
    {
        // 内部创建 io_context 并交给 Server 持有；收到消息后由 HandleMessage 回调处理
        server_ptr = Net::Server::CreateServer(handler, static_cast<unsigned short>(port));
    }
    catch (const std::exception& e)
    {
        Utils::Out::Release::outErr(std::string("创建网络服务器失败：") + e.what());
        server_ptr.reset();
        return;
    }

    // 注册停止回调：信号处理线程只负责停服，真正的 join 和资源清理由 RunServer 主线程完成
    std::weak_ptr<Net::Server::Server> weakServer = server_ptr;
    Utils::Exit::registerStopCallback(
        [weakServer]()
        {
            if (auto server = weakServer.lock())
            {
                server->stop();
            }
        });

    try
    {
        server_ptr->start();
    }
    catch (const std::exception& e)
    {
        Utils::Out::Release::outErr(std::string("服务器启动失败：") + e.what());
        server_ptr.reset();
        return;
    }

    Utils::Out::Release::outMsg("服务器启动，监听端口 " + std::to_string(port) + " ...等待连接中");

    // IO 线程运行事件循环；业务回调在 IO 线程中执行
    Net::Server::IORunner ioRunner(server_ptr->io());

    // 主线程等待退出信号（Utils::init() 已安装 Ctrl+C / 关闭窗口处理）
    Utils::Exit::waitExit();

    Utils::Out::Release::outMsg("服务器正在退出...");

    // 停止服务器（幂等，可安全重复调用）并等待 IO 线程退出
    server_ptr->stop();
    ioRunner.join();

    // 资源清理
    ShutDownMySQL();
    server_ptr.reset();
}

// 启动MySQL
void StartMySQL()
{
    Utils::Out::Release::outMsg("正在创建MySQL连接池");

    Sql::MySQL::Config connectionConfig;
    connectionConfig.host = ip;
    connectionConfig.port = static_cast<unsigned short>(sql_port);
    connectionConfig.user = user;
    connectionConfig.password = password;
    connectionConfig.database = db;
    connectionConfig.connectTimeoutSeconds = TimeOut;

    Sql::DbPoolConfig poolConfig;
    poolConfig.initSize = static_cast<int>(InitSize);
    poolConfig.maxSize = static_cast<int>(MaxSize);
    poolConfig.idleTimeoutSeconds = static_cast<int>(TimeMax);
    poolConfig.waitQueueMax = Wait_Queue_Max;

    // 通用连接池只负责池化；MySQL 连接由适配组件的工厂创建
    pool = &Sql::DbPool::Instance();
    if (!pool->init(poolConfig,
                    [connectionConfig](bool tempConnect) -> Sql::Connection*
                    {
                        auto* conn = new Sql::MySQL::Connection(tempConnect);
                        if (!conn->Connect(connectionConfig))
                        {
                            delete conn;
                            return nullptr;
                        }
                        return conn;
                    }))
    {
        Utils::Out::Release::outErr("MySQL连接池初始化失败");
        pool = nullptr;
        return;
    }

    InitMySQL = true;

    Utils::Out::Release::outMsg("创建MySQL连接池成功");
}

// 将通用 QueryResult 格式化为回复文本
std::string recv_select(int type, const Sql::QueryResult& result)
{
    if (!result.ok)
    {
        Utils::Out::Release::outMsg("未查询数据");
        return "查询失败";
    }

    if (result.data.rows.empty())
    {
        Utils::Out::Release::outMsg("未查询数据");
        return "查询成功，无数据";
    }

    Utils::Out::Release::outMsg("查询到数据!开始解析并构建回复");

    webuser::WebUser Select_user;

    switch (type)
    {
    case 1:
    {
        const Sql::QueryRow& row = result.data.rows.front();
        const auto cell = [&row](std::size_t index) -> const std::string*
        { return index < row.size() && row[index].has_value() ? &(*row[index]) : nullptr; };

        const std::string* uid = cell(0);
        const std::string* name = cell(1);
        const std::string* password = cell(2);
        const std::string* permissions = cell(3);

        Select_user.set_uid(uid ? static_cast<uint32_t>(std::strtoul(uid->c_str(), nullptr, 10)) : 0);
        Select_user.set_name(name ? *name : "");
        Select_user.set_password(password ? *password : "");
        Select_user.set_permissions(permissions
                                        ? static_cast<uint32_t>(std::strtoul(permissions->c_str(), nullptr, 10))
                                        : 0);
        break;
    }
    default:
        break;
    }

    std::string reply = Select_user.SerializeAsString();

    Utils::Out::Release::outMsg("构建完成！");

    return reply.empty() ? "查询成功，无数据" : reply;
}

// 构建队列
Sql::MySQLTask BuildMySQLTask(const int& type, const std::string& msg)
{
    Utils::Out::Release::outMsg("开始构建任务队列");

    switch (type)
    {
    // 当type为1时查询
    case 1:
    {
        Utils::Out::Release::outMsg("为查询请求，开始转化成对应查询");

        // 查看查询类型
        sql::select select;
        if (!select.ParseFromString(msg))
        {
            return nullptr;
        }

        switch (select.type())
        {

        // 当为查询用户
        case 1:
        {
            // 转化为查询用户
            sql::CheckUser CheckUser;
            if (!CheckUser.ParseFromString(select.msg()))
            {
                return nullptr;
            }

            return [select, CheckUser](Sql::MySQL::Connection* conn) -> std::string
            {
                const std::vector<Sql::DbCondition> conditions{
                    {"name", Sql::DbCompareOp::Equal, CheckUser.name()}};
                return recv_select(select.type(),
                                   conn->SelectWhere("*", CheckUser.head().table(), conditions));
            };
        }
        default:
            return nullptr;
        }
    }
    default:
        return nullptr;
    }
}

// 将MySQL打包成任务
void MySQLWork(std::shared_ptr<Net::Server::Session> session, unsigned long long msg_id, int node_type,
               const std::string& request_data)
{
    Utils::Out::Release::outMsg("正在将请求打包成任务");

    // 根据 type 构造业务 task
    Sql::MySQLTask task = BuildMySQLTask(node_type, request_data);

    Utils::Out::Release::outMsg("校验打包任务");

    // 未知类型 或 参数不完整
    if (!task)
    {
        ReplyTo(session, msg_id, "未知操作类型或参数缺失");
        return;
    }

    Utils::Out::Release::outMsg("准备获取连接");

    // 非阻塞尝试拿连接
    std::shared_ptr<Sql::Connection> leased = pool->GetConnection();

    if (leased)
    {
        Utils::Out::Release::outMsg("获取到连接，放入到线程池队列等待执行");
        auto conn = leased->AsShared<Sql::MySQL::Connection>();
        if (!conn)
        {
            Utils::Out::Release::outErr("借出的连接不是可共享的 MySQL 连接");
            pool->ReConnection(std::move(leased));
            ReplyTo(session, msg_id, "服务器内部错误");
            return;
        }
        // 有连接：打包完整任务给线程池
        threadpool->enques([task, conn, session, msg_id]() { RunTaskAndReply(task, conn, session, msg_id); });
    }
    else
    {
        Utils::Out::Release::outMsg("当前连接池耗尽，正在等待连接");
        // 无连接：注册等待回调
        bool ok = pool->WaitForConnection(
            [task, session, msg_id](std::shared_ptr<Sql::Connection> leasedConn)
            {
                if (leasedConn == nullptr)
                {
                    return;
                }
                auto conn = leasedConn->AsShared<Sql::MySQL::Connection>();
                if (!conn)
                {
                    Utils::Out::Release::outErr("等待得到的连接不是可共享的 MySQL 连接");
                    if (pool)
                    {
                        pool->ReConnection(std::move(leasedConn));
                    }
                    ReplyTo(session, msg_id, "服务器内部错误");
                    return;
                }
                Utils::Out::Release::outMsg("查看线程池是否初始化");
                if (threadpool)
                {
                    threadpool->enques([task, conn, session, msg_id]()
                                       { RunTaskAndReply(task, conn, session, msg_id); });
                }
                else if (pool)
                {
                    Utils::Out::Release::outErr("未初始化线程池，归还连接");
                    pool->ReConnection(std::move(leasedConn));
                }
            });

        if (!ok)
        {
            // 限流拒绝：等待队列满了
            Utils::Out::Release::outMsg("等待队列已满，拒绝请求");
            ReplyTo(session, msg_id, "服务器繁忙，请稍后重试");
        }
    }
}

// 停止工作
void ShutDownMySQL()
{
    // 防止重复进入
    static std::mutex mtx;
    std::lock_guard<std::mutex> lock(mtx);

    if (threadpool)
    {
        // 析构会 join 等待所有任务完成
        threadpool.reset();
        threadpool = nullptr;
    }

    // 关闭通用连接池（单例本身保留）
    if (InitMySQL.exchange(false) && pool)
    {
        pool->shutdown();
    }
    pool = nullptr;

    InitMySQL = false;

    Utils::Out::Release::outMsg("MySQL服务已关闭");
}

// 线程池和连接池初始化
void Start()
{
    Utils::Out::Release::outMsg("MySQL连接池是否已经初始化");
    // 检查是否初始化
    if (InitMySQL)
    {
        Utils::Out::Release::outMsg("已经初始化MySQL连接池！");
        return;
    }

    StartMySQL();

    if (!InitMySQL)
    {
        return;
    }

    Utils::Out::Release::outMsg("正在检查是否创建了线程池");

    // 创建连接池
    if (!threadpool)
    {
        threadpool = std::make_unique<ThreadPool::ThreadPool>(ThreadPoolSize);
    }
}

// 执行任务并回复、归还连接（线程池工作线程中执行）
void RunTaskAndReply(Sql::MySQLTask task, std::shared_ptr<Sql::MySQL::Connection> conn,
                     std::shared_ptr<Net::Server::Session> session,
                     unsigned long long msg_id)
{
    Utils::Out::Release::outMsg("检查连接池是否创建");

    if (!conn || !pool)
    {
        ReplyTo(session, msg_id, "服务器内部错误");
        return;
    }

    std::string reply;

    try
    {
        reply = task(conn.get()); // 执行特化函数
    }
    catch (const std::exception& e)
    {
        reply = std::string("执行失败：") + e.what();
    }
    catch (...)
    {
        reply = "执行失败：未知异常";
    }

    Utils::Out::Release::outMsg("构建完成，先归还连接");

    // 归还连接
    pool->ReConnection(std::move(conn));

    // 回复
    ReplyTo(session, msg_id, reply);
}
