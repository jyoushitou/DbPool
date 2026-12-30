/// @file        fake_pg_dump.cpp
/// @brief       PostgreSQL 备份冒烟测试使用的可控 pg_dump 替身
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace
{
    std::string GetOption(const std::vector<std::string>& arguments, const std::string& name)
    {
        for (std::size_t i = 0; i + 1 < arguments.size(); ++i)
        {
            if (arguments[i] == name)
            {
                return arguments[i + 1];
            }
        }
        return {};
    }

    std::string GetValueOption(const std::vector<std::string>& arguments, const std::string& name,
                               const std::string& fallback)
    {
        const std::string value = GetOption(arguments, name);
        return value.empty() ? fallback : value;
    }

    std::string GetEnvironment(const char* name)
    {
        const char* value = std::getenv(name);
        return value != nullptr ? std::string(value) : std::string();
    }
} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc));
    for (int i = 1; i < argc; ++i)
    {
        arguments.emplace_back(argv[i]);
    }

    std::string format = "plain";
    for (const std::string& argument : arguments)
    {
        constexpr const char* formatPrefix = "--format=";
        const std::string formatOption(formatPrefix);
        if (argument.compare(0, formatOption.size(), formatOption) == 0)
        {
            format = argument.substr(formatOption.size());
        }
    }
    const std::string dbname = GetOption(arguments, "--dbname");

    if (dbname == "fail_database")
    {
        std::fprintf(stderr, "fake pg_dump failure\n");
        return 7;
    }

    const std::string outputPath = GetOption(arguments, "--file");
    if (outputPath.empty())
    {
        std::fprintf(stderr, "fake pg_dump: missing --file\n");
        return 2;
    }

    const std::string password = GetEnvironment("PGPASSWORD");
    bool passwordInArguments = false;
    if (!password.empty())
    {
        for (const std::string& argument : arguments)
        {
            if (argument == password)
            {
                passwordInArguments = true;
                break;
            }
        }
    }

    std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
    if (!output)
    {
        std::fprintf(stderr, "fake pg_dump: could not open output file\n");
        return 3;
    }
    output << "fake pg_dump\n";
    output << "dbname=" << dbname << "\n";
    output << "host=" << GetValueOption(arguments, "--host", "") << "\n";
    output << "port=" << GetValueOption(arguments, "--port", "") << "\n";
    output << "username=" << GetValueOption(arguments, "--username", "") << "\n";
    output << "format=" << format << "\n";
    output << "password_present=" << (!password.empty() ? 1 : 0) << "\n";
    output << "password_in_args=" << (passwordInArguments ? 1 : 0) << "\n";
    output << "sslmode=" << GetEnvironment("PGSSLMODE") << "\n";
    output << "appname=" << GetEnvironment("PGAPPNAME") << "\n";
    output << "timeout=" << GetEnvironment("PGCONNECT_TIMEOUT") << "\n";
    output.flush();
    return output.good() ? 0 : 4;
}
