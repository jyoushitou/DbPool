/// @file        fake_mysqldump.cpp
/// @brief       MySQL 备份冒烟测试使用的可控 mysqldump 替身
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

    bool HasOption(const std::vector<std::string>& arguments, const std::string& name)
    {
        for (const std::string& argument : arguments)
        {
            if (argument == name)
            {
                return true;
            }
        }
        return false;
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

    const std::string database = arguments.empty() ? std::string() : arguments.back();
    if (database == "fail_database")
    {
        std::fprintf(stderr, "fake mysqldump failure\n");
        return 7;
    }

    const std::string outputPath = GetOption(arguments, "--result-file");
    if (outputPath.empty())
    {
        std::fprintf(stderr, "fake mysqldump: missing --result-file\n");
        return 2;
    }

    const std::string password = GetEnvironment("MYSQL_PWD");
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
        std::fprintf(stderr, "fake mysqldump: could not open output file\n");
        return 3;
    }
    output << "fake mysqldump\n";
    output << "dbname=" << database << "\n";
    output << "host=" << GetOption(arguments, "--host") << "\n";
    output << "port=" << GetOption(arguments, "--port") << "\n";
    output << "user=" << GetOption(arguments, "--user") << "\n";
    output << "single_transaction=" << (HasOption(arguments, "--single-transaction") ? 1 : 0) << "\n";
    output << "routines=" << (HasOption(arguments, "--routines") ? 1 : 0) << "\n";
    output << "events=" << (HasOption(arguments, "--events") ? 1 : 0) << "\n";
    output << "triggers=" << (HasOption(arguments, "--triggers") ? 1 : 0) << "\n";
    output << "no_tablespaces=" << (HasOption(arguments, "--no-tablespaces") ? 1 : 0) << "\n";
    output << "hex_blob=" << (HasOption(arguments, "--hex-blob") ? 1 : 0) << "\n";
    output << "password_present=" << (!password.empty() ? 1 : 0) << "\n";
    output << "password_in_args=" << (passwordInArguments ? 1 : 0) << "\n";
    output.flush();
    return output.good() ? 0 : 4;
}
