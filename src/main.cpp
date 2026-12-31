// model-router: resident OpenAI-compatible entrance that
// switches backends (Maya / llama.cpp / OpenVINO) by model name.
//
//   model-router <model-router.ini> [--check] [--host H] [--port N]
//
// Example (Windows):  C:\ai\model-router.exe C:\ai\model-router.ini
// Clients then talk to http://127.0.0.1:8090/v1/chat/completions
// (host/port from the [router] config section). Backends are
// started on demand by their config command and stopped on
// eviction or Ctrl+C. --check only prints the routing table.

#include "router/config.hpp"
#include "router/http.hpp"
#include "router/process.hpp"
#include "router/router_server.hpp"
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{

std::atomic<bool> g_stop{false};

void onSignal(int)
{
    g_stop.store(true);
}

bool readConfigFile(const char* path, std::string& text)
{
    std::FILE* file = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&file, path, "rb") != 0)
    {
        file = nullptr;
    }
#else
    file = std::fopen(path, "rb");
#endif
    if (file == nullptr)
    {
        return false;
    }
    char buffer[4096];
    bool ok = true;
    while (true)
    {
        size_t count = std::fread(buffer, 1, sizeof(buffer), file);
        if (count > 0)
        {
            text.append(buffer, count);
        }
        if (count < sizeof(buffer))
        {
            if (std::ferror(file) != 0)
            {
                ok = false;
            }
            break;
        }
    }
    if (std::fclose(file) != 0)
    {
        ok = false;
    }
    return ok;
}

const char* backendName(router::Backend backend)
{
    if (backend == router::Backend::Maya)
    {
        return "maya";
    }
    else if (backend == router::Backend::LlamaCpp)
    {
        return "llama";
    }
    else if (backend == router::Backend::OpenVino)
    {
        return "openvino";
    }
    else
    {
        return "external";
    }
}

std::string envValue(const std::string& name)
{
#if defined(_MSC_VER)
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, name.c_str()) != 0 ||
        value == nullptr)
    {
        return "";
    }
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name.c_str());
    return value == nullptr ? "" : value;
#endif
}

void printTable(const router::Config& cfg)
{
    std::cout << "router http://" << cfg.router.host << ":"
              << cfg.router.port << "/v1/chat/completions"
              << " device vram=" << cfg.device.vram_gb
              << "GB ram=" << cfg.device.ram_gb << "GB"
              << " auth=" << (cfg.auth.enabled ? "on" : "off")
              << "\n";
    for (const auto& m : cfg.models)
    {
        std::cout << m.id << " backend=" << backendName(m.backend)
                  << " port=" << m.port << " ctx=" << m.ctx
                  << " vision=" << (m.vision ? "on" : "off")
                  << " peak_vram=" << m.peak_vram_gb
                  << " peak_ram=" << m.peak_ram_gb << "\n";
        if (m.peak_vram_gb == 0 && m.peak_ram_gb == 0)
        {
            std::cout << "  warning: peak uncalibrated\n";
        }
        if (m.command.empty() ||
            m.command.find('<') != std::string::npos)
        {
            std::cout << "  warning: start command is a "
                         "placeholder; an already-running "
                         "backend on port "
                      << m.port << " will be adopted\n";
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::cerr << "usage: model-router <model-router.ini> "
                     "[--check] [--host H] [--port N]\n";
        return 2;
    }
    bool check_only = false;
    std::string host_override;
    int port_override = 0;
    for (int i = 2; i < argc; i++)
    {
        std::string arg = argv[i];
        if (arg == "--check")
        {
            check_only = true;
        }
        else if (arg == "--host" && i + 1 < argc)
        {
            host_override = argv[++i];
        }
        else if (arg == "--port" && i + 1 < argc)
        {
            port_override = std::stoi(argv[++i]);
        }
        else
        {
            std::cerr << "unknown argument: " << arg << "\n";
            return 2;
        }
    }

    std::string text;
    if (!readConfigFile(argv[1], text))
    {
        std::cerr << "cannot open config: " << argv[1] << "\n";
        return 2;
    }
    router::ConfigParser parser;
    router::Config cfg;
    std::string error;
    if (!parser.parse(text, cfg, error))
    {
        std::cerr << "config error: " << error << "\n";
        return 1;
    }
    if (!host_override.empty())
    {
        cfg.router.host = host_override;
    }
    if (port_override > 0)
    {
        cfg.router.port = port_override;
    }
    printTable(cfg);
    if (check_only)
    {
        return 0;
    }
    if (cfg.models.empty())
    {
        std::cerr << "config error: no [model:...] sections\n";
        return 1;
    }

    std::string expected_key;
    if (cfg.auth.enabled)
    {
        expected_key = envValue(cfg.auth.api_key_env);
        if (expected_key.empty())
        {
            std::cerr << "auth is enabled but environment "
                         "variable "
                      << cfg.auth.api_key_env
                      << " is not set; refusing to start\n";
            return 1;
        }
    }

    router::ProcessBackend backend(cfg.router.log_dir,
                                   cfg.router.startup_timeout_sec,
                                   cfg.router.stop_timeout_sec);
    router::HttpForwarder forwarder;
    router::RouterCore core(cfg, backend, forwarder, expected_key);

    router::HttpServer server;
    if (!server.listenOn(cfg.router.host, cfg.router.port, error))
    {
        std::cerr << "listen error: " << error << "\n";
        return 1;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::cout << "listening on http://" << cfg.router.host << ":"
              << cfg.router.port
              << "/v1/chat/completions (Ctrl+C to stop)\n"
              << std::flush;

    server.serve(
        [&core](const router::HttpRequest& request,
                router::HttpResponder& responder)
        {
            auto on_head =
                [&responder](int status,
                             const std::string& content_type)
            {
                return responder.sendStreamHead(status,
                                                content_type);
            };
            auto on_chunk =
                [&responder](const std::string& chunk)
            {
                return responder.write(chunk);
            };
            router::RouterResponse response =
                core.handle(request, on_head, on_chunk);
            if (!response.streamed)
            {
                std::string extra;
                if (response.retry_after_sec > 0)
                {
                    extra = "Retry-After: " +
                            std::to_string(
                                response.retry_after_sec) +
                            "\r\n";
                }
                responder.send(response.status,
                               response.content_type,
                               response.body, extra);
            }
        },
        g_stop);

    std::cout << "stopping backends...\n";
    core.shutdown();
    backend.stopAll();
    std::cout << "stopped\n";
    return 0;
}
