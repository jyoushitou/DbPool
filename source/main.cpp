#include "SQLWork.h"

int main()
{
    Utils::init();

    // 优先使用 service.txt 里的服务配置；没有配置文件时回退为 SQL 服务（2）
    const auto serviceConfig = Utils::ServiceID::currentServiceConfig();
    if (!serviceConfig.fromFile)
    {
        Utils::ServiceID::serviceID = Utils::ServiceID::SQL;
        Utils::Out::Release::outWarn("未从 service.txt 读到服务编号（" + serviceConfig.error + "），回退为 SQL");
    }
    Utils::Out::Release::outMsg("服务编号：" + Utils::ServiceID::serviceName());

    // 默认监听 60908（RunServer 的默认参数）
    RunServer();

    Utils::Out::Release::outMsg("MySQL微服务已退出");

    return 0;
}
