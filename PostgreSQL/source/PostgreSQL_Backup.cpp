/// @file        PostgreSQL/source/PostgreSQL_Backup.cpp
/// @brief       PostgreSQL 备份组件实现：继承 DbPoolBackupBase，调用 pg_dump 并注册到 DbPool
/// @author      jyoushitou
/// @date        2026-12-30
/// @copyright   Copyright (c) 2026

#include "PostgreSQL_Backup.h"

#include "DbPool.h"
#include "PostgreSQL_Connection.h"

#include <algorithm>
#include <cctype>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace Sql::PostgreSQL
{
    namespace
    {
        namespace fs = std::filesystem;

        /// @brief 子进程执行结果
        struct ProcessOutput
        {
            bool started = false; ///< 是否成功启动
            int exitCode = -1;    ///< 进程退出码；启动或等待失败时为 -1
            std::string log;      ///< 合并的 stdout / stderr 内容
            std::string error;    ///< 启动、等待或创建日志失败原因
        };

        /// @brief 构造时删除旧日志文件，析构时清理日志
        class LogFileGuard
        {
        public:
            explicit LogFileGuard(fs::path path) : path_(std::move(path))
            {
                std::error_code error;
                fs::remove(path_, error);
            }

            ~LogFileGuard()
            {
                std::error_code error;
                fs::remove(path_, error);
            }

            LogFileGuard(const LogFileGuard&) = delete;
            LogFileGuard& operator=(const LogFileGuard&) = delete;

        private:
            fs::path path_;
        };

        /// @brief 读取子进程输出的日志文件；读取失败时返回空字符串
        std::string ReadLogFile(const fs::path& path)
        {
            std::ifstream stream(path, std::ios::binary);
            if (!stream)
            {
                return {};
            }
            return std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        }

        /// @brief 去掉日志首尾空白并限制保留的最大长度
        std::string TrimProcessLog(std::string text)
        {
            const auto isSpace = [](char value)
            { return std::isspace(static_cast<unsigned char>(value)) != 0; };
            const auto begin = std::find_if(text.begin(), text.end(), [&](char value) { return !isSpace(value); });
            const auto end =
                std::find_if(text.rbegin(), text.rend(), [&](char value) { return !isSpace(value); }).base();
            if (begin >= end)
            {
                return {};
            }
            text.assign(begin, end);
            constexpr std::size_t maxLength = 4096;
            if (text.size() > maxLength)
            {
                text.erase(0, text.size() - maxLength);
                text = "..." + text;
            }
            return text;
        }

        /// @brief 将数据库名转换为可用于备份文件名和保留策略的源标识
        std::string SanitizeSourceLabel(const std::string& database)
        {
            std::string label;
            label.reserve(database.size());
            for (const unsigned char value : database)
            {
                if (value < 0x20 || value == 0x7f || value == '<' || value == '>' || value == ':' || value == '"' ||
                    value == '/' || value == '\\' || value == '|' || value == '?' || value == '*')
                {
                    label.push_back('_');
                }
                else
                {
                    label.push_back(static_cast<char>(value));
                }
            }
            while (!label.empty() && (label.back() == ' ' || label.back() == '.'))
            {
                label.back() = '_';
            }
            if (label.empty() || label == "." || label == "..")
            {
                label = "postgresql";
            }
            return label;
        }

#ifdef _WIN32
        /// @brief UTF-8 转换为 UTF-16
        std::wstring Utf8ToWide(const std::string& text)
        {
            if (text.empty())
            {
                return {};
            }
            const int length =
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
            if (length <= 0)
            {
                throw std::runtime_error("无效的 UTF-8 字符串");
            }
            std::wstring result(static_cast<std::size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(),
                                length);
            return result;
        }

        /// @brief 获取 Windows 系统错误文本
        std::string WindowsErrorMessage(DWORD code)
        {
            char* buffer = nullptr;
            const DWORD length = FormatMessageA(
                FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                code, 0, reinterpret_cast<char*>(&buffer), 0, nullptr);
            std::string message;
            if (length > 0 && buffer != nullptr)
            {
                message.assign(buffer, length);
                LocalFree(buffer);
            }
            while (!message.empty() && (message.back() == '\r' || message.back() == '\n' || message.back() == ' '))
            {
                message.pop_back();
            }
            if (message.empty())
            {
                message = "Windows 错误码 " + std::to_string(code);
            }
            return message;
        }

        /// @brief 按 Windows 命令行规则转义一个参数
        std::wstring QuoteWindowsArgument(const std::wstring& argument)
        {
            if (argument.empty())
            {
                return L"\"\"";
            }
            if (argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)
            {
                return argument;
            }

            std::wstring result;
            result.push_back(L'"');
            std::size_t backslashes = 0;
            for (const wchar_t c : argument)
            {
                if (c == L'\\')
                {
                    ++backslashes;
                    continue;
                }
                if (c == L'"')
                {
                    result.append(backslashes * 2 + 1, L'\\');
                    result.push_back(L'"');
                    backslashes = 0;
                    continue;
                }
                if (backslashes > 0)
                {
                    result.append(backslashes, L'\\');
                    backslashes = 0;
                }
                result.push_back(c);
            }
            if (backslashes > 0)
            {
                result.append(backslashes * 2, L'\\');
            }
            result.push_back(L'"');
            return result;
        }

        wchar_t LowerAsciiWide(wchar_t value)
        {
            return value >= L'A' && value <= L'Z' ? static_cast<wchar_t>(value - L'A' + L'a') : value;
        }

        bool StartsWithIgnoreCase(const std::wstring& text, const std::wstring& prefix)
        {
            if (text.size() < prefix.size())
            {
                return false;
            }
            for (std::size_t i = 0; i < prefix.size(); ++i)
            {
                if (LowerAsciiWide(text[i]) != LowerAsciiWide(prefix[i]))
                {
                    return false;
                }
            }
            return true;
        }

        /// @brief 在当前环境基础上追加或覆盖环境变量，生成 CreateProcessW 环境块
        std::wstring BuildEnvironmentBlock(const std::vector<std::pair<std::string, std::string>>& overrides)
        {
            std::vector<std::wstring> entries;
            LPWCH environment = GetEnvironmentStringsW();
            if (environment == nullptr)
            {
                throw std::runtime_error("读取进程环境变量失败");
            }
            for (LPWCH current = environment; *current != L'\0'; current += std::wcslen(current) + 1)
            {
                entries.emplace_back(current);
            }
            FreeEnvironmentStringsW(environment);

            for (const auto& item : overrides)
            {
                const std::wstring prefix = Utf8ToWide(item.first) + L"=";
                entries.erase(
                    std::remove_if(entries.begin(), entries.end(),
                                   [&prefix](const std::wstring& entry) { return StartsWithIgnoreCase(entry, prefix); }),
                    entries.end());
                entries.push_back(prefix + Utf8ToWide(item.second));
            }
            std::sort(entries.begin(), entries.end(), [](const std::wstring& left, const std::wstring& right)
                      { return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN; });

            std::wstring block;
            for (const std::wstring& entry : entries)
            {
                block += entry;
                block.push_back(L'\0');
            }
            block.push_back(L'\0');
            return block;
        }

        /// @brief 启动子进程并等待其退出，stdout/stderr 合并写入日志文件
        ProcessOutput RunProcess(const std::string& executable, const std::vector<std::string>& arguments,
                                 const std::vector<std::pair<std::string, std::string>>& environmentOverrides,
                                 const fs::path& logPath)
        {
            ProcessOutput result;

            std::vector<std::wstring> wideArguments;
            wideArguments.reserve(arguments.size() + 1);
            wideArguments.push_back(Utf8ToWide(executable));
            for (const std::string& argument : arguments)
            {
                wideArguments.push_back(Utf8ToWide(argument));
            }
            std::wstring commandLine;
            for (std::size_t i = 0; i < wideArguments.size(); ++i)
            {
                if (i != 0)
                {
                    commandLine.push_back(L' ');
                }
                commandLine += QuoteWindowsArgument(wideArguments[i]);
            }

            const std::wstring environmentBlock = BuildEnvironmentBlock(environmentOverrides);
            SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
            const std::wstring wideLogPath = logPath.wstring();
            HANDLE logHandle =
                CreateFileW(wideLogPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
            if (logHandle == INVALID_HANDLE_VALUE)
            {
                result.error = "创建 pg_dump 日志文件失败：" + WindowsErrorMessage(GetLastError());
                return result;
            }
            HANDLE inputHandle = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (inputHandle == INVALID_HANDLE_VALUE)
            {
                const DWORD errorCode = GetLastError();
                CloseHandle(logHandle);
                result.error = "打开空输入设备失败：" + WindowsErrorMessage(errorCode);
                return result;
            }

            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = inputHandle;
            startup.hStdOutput = logHandle;
            startup.hStdError = logHandle;

            std::vector<wchar_t> commandBuffer(commandLine.begin(), commandLine.end());
            commandBuffer.push_back(L'\0');
            PROCESS_INFORMATION process{};
            const BOOL created =
                CreateProcessW(nullptr, commandBuffer.data(), nullptr, nullptr, TRUE,
                               CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                               const_cast<wchar_t*>(environmentBlock.data()), nullptr, &startup, &process);
            const DWORD createError = created ? ERROR_SUCCESS : GetLastError();
            CloseHandle(inputHandle);
            CloseHandle(logHandle);
            if (!created)
            {
                result.error = "启动 pg_dump 失败：" + WindowsErrorMessage(createError);
                return result;
            }

            result.started = true;
            const DWORD waitResult = WaitForSingleObject(process.hProcess, INFINITE);
            DWORD exitCode = 0;
            if (waitResult != WAIT_OBJECT_0 || !GetExitCodeProcess(process.hProcess, &exitCode))
            {
                const DWORD errorCode = GetLastError();
                result.error = "等待 pg_dump 结束失败：" + WindowsErrorMessage(errorCode);
            }
            else
            {
                result.exitCode = static_cast<int>(exitCode);
            }
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            result.log = ReadLogFile(logPath);
            return result;
        }
#else
        /// @brief 启动子进程并等待其退出，stdout/stderr 合并写入日志文件
        ProcessOutput RunProcess(const std::string& executable, const std::vector<std::string>& arguments,
                                 const std::vector<std::pair<std::string, std::string>>& environmentOverrides,
                                 const fs::path& logPath)
        {
            ProcessOutput result;

            std::vector<std::string> argumentStorage;
            argumentStorage.reserve(arguments.size() + 1);
            argumentStorage.push_back(executable);
            argumentStorage.insert(argumentStorage.end(), arguments.begin(), arguments.end());
            std::vector<char*> argumentPointers;
            argumentPointers.reserve(argumentStorage.size() + 1);
            for (std::string& argument : argumentStorage)
            {
                argumentPointers.push_back(argument.data());
            }
            argumentPointers.push_back(nullptr);

            std::vector<std::string> environmentStorage;
            if (environ != nullptr)
            {
                for (char** current = environ; *current != nullptr; ++current)
                {
                    environmentStorage.emplace_back(*current);
                }
            }
            for (const auto& item : environmentOverrides)
            {
                const std::string prefix = item.first + "=";
                environmentStorage.erase(
                    std::remove_if(environmentStorage.begin(), environmentStorage.end(),
                                   [&prefix](const std::string& entry)
                                   { return entry.compare(0, prefix.size(), prefix) == 0; }),
                    environmentStorage.end());
                environmentStorage.push_back(prefix + item.second);
            }
            std::vector<char*> environmentPointers;
            environmentPointers.reserve(environmentStorage.size() + 1);
            for (std::string& entry : environmentStorage)
            {
                environmentPointers.push_back(entry.data());
            }
            environmentPointers.push_back(nullptr);

            const int logDescriptor = ::open(logPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (logDescriptor < 0)
            {
                result.error = "创建 pg_dump 日志文件失败：" + std::string(std::strerror(errno));
                return result;
            }

            posix_spawn_file_actions_t actions;
            const int initResult = ::posix_spawn_file_actions_init(&actions);
            if (initResult != 0)
            {
                ::close(logDescriptor);
                result.error =
                    "准备 pg_dump 输出重定向失败：" + std::string(std::strerror(initResult));
                return result;
            }
            int actionResult = ::posix_spawn_file_actions_adddup2(&actions, logDescriptor, STDOUT_FILENO);
            if (actionResult == 0)
            {
                actionResult = ::posix_spawn_file_actions_adddup2(&actions, logDescriptor, STDERR_FILENO);
            }
            if (actionResult != 0)
            {
                ::posix_spawn_file_actions_destroy(&actions);
                ::close(logDescriptor);
                result.error = "准备 pg_dump 输出重定向失败：" + std::string(std::strerror(actionResult));
                return result;
            }

            pid_t pid = -1;
            const int spawnResult = ::posix_spawnp(&pid, executable.c_str(), &actions, nullptr, argumentPointers.data(),
                                                   environmentPointers.data());
            ::posix_spawn_file_actions_destroy(&actions);
            ::close(logDescriptor);
            if (spawnResult != 0)
            {
                result.error = "启动 pg_dump 失败：" + std::string(std::strerror(spawnResult));
                return result;
            }

            result.started = true;
            int status = 0;
            pid_t waited = -1;
            do
            {
                waited = ::waitpid(pid, &status, 0);
            } while (waited == -1 && errno == EINTR);
            if (waited == -1)
            {
                result.error = "等待 pg_dump 结束失败：" + std::string(std::strerror(errno));
            }
            else if (WIFEXITED(status))
            {
                result.exitCode = WEXITSTATUS(status);
            }
            else if (WIFSIGNALED(status))
            {
                result.exitCode = 128 + WTERMSIG(status);
                result.error = "pg_dump 被信号终止";
            }
            else
            {
                result.error = "pg_dump 结束状态异常";
            }
            result.log = ReadLogFile(logPath);
            return result;
        }
#endif
    } // namespace

    /// @brief 构造 PostgreSQL 备份组件
    PostgreSQLBackupComponent::PostgreSQLBackupComponent() : DbPoolBackupBase("postgresql")
    {
    }

    /// @brief 校验 PostgreSQL 配置并生成携带连接快照的 Database 备份源
    bool PostgreSQLBackupComponent::ResolveSource(const std::any& connectionConfig, DbPoolBackupSource& source,
                                                  std::string& error)
    {
        source = DbPoolBackupSource{};
        error.clear();

        const Config* config = std::any_cast<Config>(&connectionConfig);
        if (config == nullptr)
        {
            error = "当前连接池不是 PostgreSQL 连接池";
            return false;
        }
        if (config->database.empty())
        {
            error = "PostgreSQL 数据库名为空，无法备份";
            return false;
        }

        source.type = DbPoolBackupSourceType::Database;
        source.identifier = SanitizeSourceLabel(config->database);
        source.connectionConfig = *config;
        return true;
    }

    /// @brief 调用 pg_dump 将当前数据库导出为 plain SQL 备份文件
    bool PostgreSQLBackupComponent::BackupToFile(const DbPoolBackupSource& source, const std::string& destination,
                                                 std::string& error)
    {
        error.clear();
        if (source.type != DbPoolBackupSourceType::Database)
        {
            error = "PostgreSQL 备份源类型不正确";
            return false;
        }
        const Config* stored = std::any_cast<Config>(&source.connectionConfig);
        if (stored == nullptr)
        {
            error = "PostgreSQL 备份源缺少连接配置";
            return false;
        }
        const Config config = *stored;
        if (destination.empty())
        {
            error = "备份目标文件为空";
            return false;
        }

        const std::string executable = config.pgDumpPath.empty() ? std::string("pg_dump") : config.pgDumpPath;
        std::vector<std::string> arguments;
        arguments.emplace_back("--no-password");
        arguments.emplace_back("--format=plain");
        if (!config.host.empty())
        {
            arguments.emplace_back("--host");
            arguments.emplace_back(config.host);
        }
        if (config.port != 0)
        {
            arguments.emplace_back("--port");
            arguments.emplace_back(std::to_string(config.port));
        }
        if (!config.user.empty())
        {
            arguments.emplace_back("--username");
            arguments.emplace_back(config.user);
        }
        arguments.emplace_back("--dbname");
        arguments.emplace_back(config.database);
        arguments.emplace_back("--file");
        arguments.emplace_back(destination);

        std::vector<std::pair<std::string, std::string>> environment;
        if (!config.password.empty())
        {
            environment.emplace_back("PGPASSWORD", config.password);
        }
        if (!config.sslMode.empty())
        {
            environment.emplace_back("PGSSLMODE", config.sslMode);
        }
        if (!config.applicationName.empty())
        {
            environment.emplace_back("PGAPPNAME", config.applicationName);
        }
        if (config.connectTimeoutSeconds > 0)
        {
            environment.emplace_back("PGCONNECT_TIMEOUT", std::to_string(config.connectTimeoutSeconds));
        }

        const fs::path logPath = fs::u8path(destination + ".pg_dump.log");
        LogFileGuard logGuard(logPath);
        ProcessOutput process = RunProcess(executable, arguments, environment, logPath);
        const std::string log = TrimProcessLog(std::move(process.log));
        if (!process.error.empty())
        {
            error = process.error;
            if (!log.empty())
            {
                error += "：" + log;
            }
            return false;
        }
        if (!process.started || process.exitCode != 0)
        {
            error = "pg_dump 执行失败（退出码 " + std::to_string(process.exitCode) + "）";
            if (!log.empty())
            {
                error += "：" + log;
            }
            return false;
        }

        std::error_code fileError;
        const fs::path outputPath = fs::u8path(destination);
        if (!fs::exists(outputPath, fileError) || fileError)
        {
            error = "pg_dump 未生成备份文件";
            if (fileError)
            {
                error += "：" + fileError.message();
            }
            return false;
        }
        if (!fs::is_regular_file(outputPath, fileError) || fileError)
        {
            error = "pg_dump 生成的备份路径不是普通文件";
            return false;
        }
        return true;
    }

    /// @brief 向 DbPool 注册 PostgreSQL 备份组件
    void Connection::RegisterBackupComponent()
    {
        DbPool::Instance().SetBackupComponent(std::make_shared<PostgreSQLBackupComponent>());
    }

    namespace
    {
        /// @brief PostgreSQL 适配组件加载时自动向 DbPool 注册备份组件
        struct PostgreSQLBackupRegistrar
        {
            PostgreSQLBackupRegistrar()
            {
                Connection::RegisterBackupComponent();
            }
        };

        const PostgreSQLBackupRegistrar g_postgresqlBackupRegistrar;
    } // namespace
} // namespace Sql::PostgreSQL
