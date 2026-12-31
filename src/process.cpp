#include "router/process.hpp"
#include "router/http.hpp"
#include "router/json.hpp"
#include <chrono>
#include <cstring>
#include <vector>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <new>
#include <thread>

#if defined(_WIN32)
// windows.h defines min/max macros unless NOMINMAX is set;
// they break std::min/std::max in any TU that includes it.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace router
{
namespace
{

bool isPlaceholder(const std::string& command)
{
    return command.empty() ||
           command.find('<') != std::string::npos;
}

// First token of a shell command, honouring one pair of
// surrounding double quotes ("C:\Program Files\...\x.bat").
std::string firstToken(const std::string& command,
                       size_t& token_end)
{
    size_t begin = command.find_first_not_of(" \t");
    if (begin == std::string::npos)
    {
        token_end = command.size();
        return "";
    }
    if (command[begin] == '"')
    {
        size_t close = command.find('"', begin + 1);
        if (close == std::string::npos)
        {
            token_end = command.size();
            return command.substr(begin + 1);
        }
        token_end = close + 1;
        return command.substr(begin + 1, close - begin - 1);
    }
    size_t end = command.find_first_of(" \t", begin);
    if (end == std::string::npos)
    {
        end = command.size();
    }
    token_end = end;
    return command.substr(begin, end - begin);
}

bool hasBatchExtension(const std::string& path)
{
    auto endsWith = [&path](const char* suffix)
    {
        size_t n = std::strlen(suffix);
        if (path.size() < n)
        {
            return false;
        }
        for (size_t i = 0; i < n; ++i)
        {
            char c = path[path.size() - n + i];
            if (c >= 'A' && c <= 'Z')
            {
                c = static_cast<char>(c - 'A' + 'a');
            }
            if (c != suffix[i])
            {
                return false;
            }
        }
        return true;
    };
    return endsWith(".bat") || endsWith(".cmd");
}

bool isAbsolutePath(const std::string& path)
{
    if (path.empty())
    {
        return false;
    }
    if (path[0] == '/' || path[0] == '\\')
    {
        return true;
    }
    // Windows drive form: C:\... or C:/...
    return path.size() >= 3 &&
           ((path[0] >= 'A' && path[0] <= 'Z') ||
            (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

// When the child starts in another directory, a relative
// command path (.\maya\START-MAYA.bat) would be looked up
// from there and break. Resolve it against the router's
// directory first, preserving what the config meant.
// A bare batch name (START-MAYA.bat) with an explicit
// working_dir is resolved inside that directory instead of
// relying on the shell searching the current directory.
std::string resolveCommandPath(const std::string& command,
                               const std::string& working_dir)
{
    size_t token_end = 0;
    std::string token = firstToken(command, token_end);
    if (token.empty() || isAbsolutePath(token))
    {
        return command;
    }
    bool bare = token.find('/') == std::string::npos &&
                token.find('\\') == std::string::npos;
    if (bare && !hasBatchExtension(token))
    {
        return command;
    }
    std::filesystem::path target(token);
    if (bare)
    {
        target = std::filesystem::path(working_dir) / token;
    }
    std::error_code ec;
    std::filesystem::path absolute =
        std::filesystem::absolute(target, ec);
    if (ec)
    {
        return command;
    }
    std::string resolved = absolute.string();
    if (resolved.find(' ') != std::string::npos)
    {
        resolved = "\"" + resolved + "\"";
    }
    return resolved + command.substr(token_end);
}

std::string logPathFor(const std::string& log_dir,
                       const std::string& id)
{
    std::string safe = id;
    for (char& c : safe)
    {
        bool ok = (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                  c == '.';
        if (!ok)
        {
            c = '_';
        }
    }
    return (std::filesystem::path(log_dir) / (safe + ".log"))
        .string();
}

void sleepMs(int ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// The router writes the first line itself, before spawning.
// A child that dies before main() runs (missing DLL, bad
// command) then still leaves a trace instead of a 0-byte
// log, and the line marks where each start begins.
void appendLogHeader(const std::string& log_path,
                     const ModelSpec& spec,
                     const std::string& working_dir)
{
    if (log_path.empty())
    {
        return;
    }
    std::FILE* file = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&file, log_path.c_str(), "ab") != 0)
    {
        file = nullptr;
    }
#else
    file = std::fopen(log_path.c_str(), "ab");
#endif
    if (file == nullptr)
    {
        std::cerr << "[router] cannot open backend log "
                  << log_path << std::endl;
        return;
    }
    std::string line = "[router] starting " + spec.id +
                       " port=" + std::to_string(spec.port) +
                       " working_dir=" +
                       (working_dir.empty()
                            ? std::string("(router cwd)")
                            : working_dir) +
                       " command=" + spec.command + "\n";
    size_t written =
        std::fwrite(line.data(), 1, line.size(), file);
    if (written != line.size())
    {
        std::cerr << "[router] cannot write backend log "
                  << log_path << std::endl;
    }
    if (std::fclose(file) != 0)
    {
        std::cerr << "[router] cannot close backend log "
                  << log_path << std::endl;
    }
}

} // namespace

std::string backendWorkingDir(const ModelSpec& spec)
{
    if (!spec.working_dir.empty())
    {
        return spec.working_dir;
    }
    size_t token_end = 0;
    std::string token = firstToken(spec.command, token_end);
    if (!hasBatchExtension(token))
    {
        return "";
    }
    size_t sep = token.find_last_of("/\\");
    if (sep == std::string::npos)
    {
        return ""; // bare START-MAYA.bat: nothing to derive
    }
    if (sep == 0)
    {
        return token.substr(0, 1); // root: \START-MAYA.bat
    }
    std::string dir = token.substr(0, sep);
    // Keep a drive root intact (C: plus separator).
    if (dir.size() == 2 && dir[1] == ':')
    {
        dir += token[sep];
    }
    return dir;
}

struct ProcessBackend::Child
{
#if defined(_WIN32)
    HANDLE process = nullptr;
    HANDLE job = nullptr;
#else
    pid_t pid = -1;
#endif
    bool adopted = false;
};

ProcessBackend::ProcessBackend(std::string log_dir,
                               int startup_timeout_sec,
                               int stop_timeout_sec)
    : log_dir_(std::move(log_dir)),
      startup_timeout_sec_(startup_timeout_sec),
      stop_timeout_sec_(stop_timeout_sec)
{
}

ProcessBackend::~ProcessBackend()
{
    stopAll();
}

bool ProcessBackend::healthy(const ModelSpec& spec)
{
    if (spec.port <= 0)
    {
        return false;
    }
    HttpClientResult result;
    bool ok = httpClientRequest("127.0.0.1", spec.port, "GET",
                                spec.health_path, "",
                                "application/json", 2, nullptr,
                                nullptr, result);
    return ok && result.status >= 200 && result.status < 300;
}

bool ProcessBackend::identityMatches(const ModelSpec& spec,
                                     std::string& reported) const
{
    reported = "";
    if (!spec.identity_check)
    {
        // llama.cpp without --alias reports the model file
        // path and Maya reports its own ids; only models
        // that opt in are checked against their alias.
        return true;
    }
    HttpClientResult result;
    bool ok = httpClientRequest("127.0.0.1", spec.port, "GET",
                                spec.models_path, "",
                                "application/json", 2, nullptr,
                                nullptr, result);
    if (!ok || result.status != 200)
    {
        return true; // no identity to check against
    }
    JsonCodec codec;
    Json root;
    std::string error;
    if (!codec.parse(result.body, root, error))
    {
        return true;
    }
    const Json* data = root.find("data");
    if (data == nullptr || data->type != Json::Type::Array ||
        data->items.empty())
    {
        return true;
    }
    reported = data->items[0].stringField("id");
    return reported.empty() || reported == spec.id;
}

bool ProcessBackend::processExited(const std::string& id) const
{
    auto it = children_.find(id);
    if (it == children_.end() || it->second->adopted)
    {
        return false;
    }
#if defined(_WIN32)
    DWORD code = 0;
    if (GetExitCodeProcess(it->second->process, &code) == 0)
    {
        return true;
    }
    return code != STILL_ACTIVE;
#else
    int status = 0;
    pid_t rc = waitpid(it->second->pid, &status, WNOHANG);
    return rc == it->second->pid || rc < 0;
#endif
}

bool ProcessBackend::waitHealthy(const ModelSpec& spec,
                                 std::string& error)
{
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::seconds(startup_timeout_sec_);
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (healthy(spec))
        {
            std::string reported;
            if (!identityMatches(spec, reported))
            {
                error = "port " + std::to_string(spec.port) +
                        " serves model '" + reported +
                        "' but '" + spec.id +
                        "' was requested; stop the other "
                        "same-port backend first";
                return false;
            }
            error.clear();
            return true;
        }
        if (processExited(spec.id))
        {
            error = "backend process for " + spec.id +
                    " exited during startup; see its log" +
                    (log_dir_.empty()
                         ? std::string("")
                         : " (" +
                               logPathFor(log_dir_, spec.id) +
                               ")");
            return false;
        }
        sleepMs(500);
    }
    error = "backend " + spec.id + " did not become healthy on " +
            "127.0.0.1:" + std::to_string(spec.port) +
            spec.health_path + " within " +
            std::to_string(startup_timeout_sec_) + "s";
    return false;
}

bool ProcessBackend::start(const ModelSpec& spec,
                           std::string& error)
{
    try
    {
        return startInternal(spec, error);
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
}

bool ProcessBackend::startInternal(const ModelSpec& spec,
                                   std::string& error)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (children_.count(spec.id) != 0)
    {
        if (healthy(spec))
        {
            error.clear();
            return true;
        }
        std::string stop_error;
        stopInternal(spec, stop_error); // restart from clean state
    }

    // Already running (started by hand, or a same-port sibling)?
    if (healthy(spec))
    {
        std::string reported;
        if (!identityMatches(spec, reported))
        {
            error = "port " + std::to_string(spec.port) +
                    " already serves model '" + reported +
                    "' but '" + spec.id +
                    "' was requested; same-port exclusive "
                    "models must be stopped before switching";
            return false;
        }
        Child* child = new Child();
        child->adopted = true;
        children_[spec.id] = child;
        std::cerr << "[router] adopted running backend "
                  << spec.id << " on port " << spec.port << std::endl;
        error.clear();
        return true;
    }

    if (isPlaceholder(spec.command))
    {
        error = "no start command configured for " + spec.id +
                " (command is empty or a <placeholder>) and "
                "nothing healthy is listening on port " +
                std::to_string(spec.port);
        return false;
    }

    // Log file for the child, when a log directory is set.
    std::string log_path;
    if (!log_dir_.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(log_dir_, ec);
        if (!ec)
        {
            log_path = logPathFor(log_dir_, spec.id);
        }
    }

    // Batch launchers (START-MAYA.bat) resolve their own
    // files from the current directory; starting them in
    // the router's directory is what made Maya fail.
    std::string working_dir = backendWorkingDir(spec);
    appendLogHeader(log_path, spec, working_dir);
    std::string spawn_command = spec.command;
    if (!working_dir.empty())
    {
        std::error_code dir_ec;
        bool is_dir = std::filesystem::is_directory(
            std::filesystem::path(working_dir), dir_ec);
        if (dir_ec || !is_dir)
        {
            error = "working_dir for " + spec.id +
                    " is not an existing directory: " +
                    working_dir +
                    " (set working_dir in the config, or fix "
                    "the directory part of command)";
            std::cerr << "[router] " << error << std::endl;
            return false;
        }
        spawn_command =
            resolveCommandPath(spec.command, working_dir);
    }

    Child* child = new Child();
#if defined(_WIN32)
    child->job = CreateJobObjectW(nullptr, nullptr);
    if (child->job != nullptr)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
        std::memset(&limits, 0, sizeof(limits));
        limits.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(child->job,
                                JobObjectExtendedLimitInformation,
                                &limits, sizeof(limits));
    }
    HANDLE log_handle = INVALID_HANDLE_VALUE;
    HANDLE nul_handle = INVALID_HANDLE_VALUE;
    if (!log_path.empty())
    {
        SECURITY_ATTRIBUTES security;
        std::memset(&security, 0, sizeof(security));
        security.nLength = sizeof(security);
        security.bInheritHandle = TRUE;
        // A plain write handle positioned at end of file.
        // FILE_APPEND_DATA alone gives the child a handle
        // its C runtime may refuse to write through, which
        // also leaves a 0-byte log.
        log_handle = CreateFileA(log_path.c_str(), GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &security, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
        if (log_handle != INVALID_HANDLE_VALUE)
        {
            SetFilePointer(log_handle, 0, nullptr, FILE_END);
        }
        else
        {
            std::cerr << "[router] cannot open backend log "
                      << log_path << " (Windows error "
                      << GetLastError() << ")" << std::endl;
        }
        nul_handle = CreateFileA("NUL", GENERIC_READ,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &security, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    STARTUPINFOA startup;
    std::memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    if (log_handle != INVALID_HANDLE_VALUE)
    {
        startup.dwFlags |= STARTF_USESTDHANDLES;
        startup.hStdOutput = log_handle;
        startup.hStdError = log_handle;
        startup.hStdInput =
            nul_handle != INVALID_HANDLE_VALUE
                ? nul_handle
                : GetStdHandle(STD_INPUT_HANDLE);
    }
    // cmd.exe /C so .bat launchers (START-MAYA.bat) work.
    std::string command_line = "cmd.exe /C " + spawn_command;
    std::vector<char> mutable_command(command_line.begin(),
                                      command_line.end());
    mutable_command.push_back('\0');
    PROCESS_INFORMATION info;
    std::memset(&info, 0, sizeof(info));
    BOOL created = CreateProcessA(
        nullptr, mutable_command.data(), nullptr, nullptr,
        log_handle != INVALID_HANDLE_VALUE ? TRUE : FALSE,
        CREATE_NEW_PROCESS_GROUP, nullptr,
        working_dir.empty() ? nullptr : working_dir.c_str(),
        &startup, &info);
    if (log_handle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(log_handle);
    }
    if (nul_handle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(nul_handle);
    }
    if (!created)
    {
        DWORD code = GetLastError();
        if (child->job != nullptr)
        {
            CloseHandle(child->job);
        }
        delete child;
        error = "CreateProcess failed for " + spec.id +
                " (Windows error " + std::to_string(code) +
                "): " + spec.command;
        return false;
    }
    child->process = info.hProcess;
    CloseHandle(info.hThread);
    if (child->job != nullptr)
    {
        AssignProcessToJobObject(child->job, child->process);
    }
#else
    int log_fd = -1;
    if (!log_path.empty())
    {
        log_fd = open(log_path.c_str(),
                      O_WRONLY | O_CREAT | O_APPEND, 0644);
    }
    pid_t pid = fork();
    if (pid < 0)
    {
        if (log_fd >= 0)
        {
            close(log_fd);
        }
        delete child;
        error = "fork failed for " + spec.id;
        return false;
    }
    if (pid == 0)
    {
        setsid(); // own process group: stop kills the tree
        int nul_fd = open("/dev/null", O_RDONLY);
        if (nul_fd >= 0)
        {
            dup2(nul_fd, STDIN_FILENO);
            close(nul_fd);
        }
        if (log_fd >= 0)
        {
            dup2(log_fd, STDOUT_FILENO);
            dup2(log_fd, STDERR_FILENO);
            close(log_fd);
        }
        if (!working_dir.empty() &&
            chdir(working_dir.c_str()) != 0)
        {
            std::string message =
                "[router] cannot chdir to working_dir " +
                working_dir + "\n";
            ssize_t ignored = write(STDERR_FILENO,
                                    message.data(),
                                    message.size());
            (void)ignored;
            _exit(126);
        }
        execl("/bin/sh", "sh", "-c", spawn_command.c_str(),
              static_cast<char*>(nullptr));
        _exit(127);
    }
    if (log_fd >= 0)
    {
        close(log_fd);
    }
    child->pid = pid;
#endif
    children_[spec.id] = child;
    std::cerr << "[router] starting " << spec.id << ": "
              << spawn_command << " (working_dir="
              << (working_dir.empty()
                      ? std::string("(router cwd)")
                      : working_dir)
              << ")" << std::endl;

    if (!waitHealthy(spec, error))
    {
        std::string stop_error;
        stopInternal(spec, stop_error);
        return false;
    }
    std::cerr << "[router] " << spec.id << " healthy on port "
              << spec.port << std::endl;
    error.clear();
    return true;
}

bool ProcessBackend::stop(const ModelSpec& spec,
                          std::string& error)
{
    try
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return stopInternal(spec, error);
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
}

bool ProcessBackend::stopInternal(const ModelSpec& spec,
                                  std::string& error)
{
    auto it = children_.find(spec.id);
    if (it == children_.end())
    {
        error.clear();
        return true; // nothing of ours to stop
    }
    Child* child = it->second;
    children_.erase(it);

    if (child->adopted)
    {
        delete child;
        std::cerr << "[router] " << spec.id
                  << " was adopted; leaving the process running "
                     "(router did not start it)\n";
        error.clear();
        return true;
    }

    std::cerr << "[router] stopping " << spec.id << std::endl;
#if defined(_WIN32)
    // Capture a crash exit code before terminating: if the
    // backend already died (GPU memory freed, no output),
    // its code is the evidence.
    DWORD exit_code = STILL_ACTIVE;
    if (child->process != nullptr)
    {
        GetExitCodeProcess(child->process, &exit_code);
    }
    if (exit_code != STILL_ACTIVE)
    {
        std::cerr << "[router] " << spec.id
                  << " already exited, exit_code=" << exit_code
                  << " (0x" << std::hex << exit_code << std::dec
                  << ")" << std::endl;
    }
    if (child->job != nullptr)
    {
        TerminateJobObject(child->job, 1);
    }
    else if (child->process != nullptr)
    {
        TerminateProcess(child->process, 1);
    }
    if (child->process != nullptr)
    {
        DWORD wait_ms =
            static_cast<DWORD>(stop_timeout_sec_) * 1000;
        WaitForSingleObject(child->process, wait_ms);
        CloseHandle(child->process);
    }
    if (child->job != nullptr)
    {
        CloseHandle(child->job); // kill-on-close reaps leftovers
    }
#else
    int status = 0;
    pid_t already = waitpid(child->pid, &status, WNOHANG);
    if (already == child->pid)
    {
        std::cerr << "[router] " << spec.id
                  << " already exited, status=" << status
                  << std::endl;
    }
    kill(-child->pid, SIGTERM);
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::seconds(stop_timeout_sec_);
    bool exited = already == child->pid;
    while (!exited &&
           std::chrono::steady_clock::now() < deadline)
    {
        pid_t rc = waitpid(child->pid, &status, WNOHANG);
        if (rc == child->pid || rc < 0)
        {
            exited = true;
            break;
        }
        sleepMs(100);
    }
    if (!exited)
    {
        kill(-child->pid, SIGKILL);
        waitpid(child->pid, &status, 0);
    }
    else
    {
        // Reap any group members that outlived the leader.
        kill(-child->pid, SIGKILL);
    }
#endif
    delete child;

    // Same-port exclusive switching: the next backend can only
    // bind once this port refuses connections.
    auto port_deadline = std::chrono::steady_clock::now() +
                         std::chrono::seconds(stop_timeout_sec_);
    while (spec.port > 0 &&
           tcpConnectable("127.0.0.1", spec.port, 200))
    {
        if (std::chrono::steady_clock::now() > port_deadline)
        {
            error = "port " + std::to_string(spec.port) +
                    " is still accepting connections after "
                    "stopping " +
                    spec.id +
                    "; another process may hold it";
            return false;
        }
        sleepMs(200);
    }
    error.clear();
    return true;
}

bool ProcessBackend::warmup(const ModelSpec& spec,
                            std::string& error)
{
    if (spec.warmup_tokens <= 0)
    {
        error.clear();
        return true;
    }
    // One tiny generation so KV/compute buffers materialize at
    // startup; a peak that does not fit fails here, not later.
    std::string body =
        "{\"model\":\"" + spec.id +
        "\",\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],"
        "\"max_tokens\":1,\"stream\":false}";
    HttpClientResult result;
    bool ok = httpClientRequest("127.0.0.1", spec.port, "POST",
                                spec.forward_path, body,
                                "application/json",
                                startup_timeout_sec_, nullptr,
                                nullptr, result);
    if (!ok || result.status != 200)
    {
        error = "warmup generation failed for " + spec.id + ": " +
                (ok ? "HTTP " + std::to_string(result.status)
                    : result.error);
        return false;
    }
    error.clear();
    return true;
}

void ProcessBackend::stopAll()
{
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& entry : children_)
        {
            ids.push_back(entry.first);
        }
    }
    for (const std::string& id : ids)
    {
        ModelSpec spec;
        spec.id = id;
        std::string error;
        stop(spec, error);
    }
}

bool ProcessBackend::startedByRouter(const std::string& id) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = children_.find(id);
    return it != children_.end() && !it->second->adopted;
}

} // namespace router
