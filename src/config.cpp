#include "router/config.hpp"
#include <cstddef>
#include <exception>
#include <new>
#include <sstream>
#include <stdexcept>

namespace router
{
namespace
{

std::string trim(const std::string& s)
{
    size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
    {
        return "";
    }
    size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

bool truthy(const std::string& v)
{
    return v == "true" || v == "1";
}

} // namespace

bool ConfigParser::parse(const std::string& text, Config& config,
                         std::string& error) const
{
    try
    {
        config = parseInternal(text);
        error.clear();
        return true;
    }
    catch (const std::bad_alloc&)
    {
        // Allocation failure is not a config error. Let it terminate
        // promptly instead of continuing with insufficient memory.
        throw;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
}

Config ConfigParser::parseInternal(const std::string& text) const
{
    Config cfg;
    ModelSpec* cur = nullptr;
    bool in_device = false;
    bool in_auth = false;
    bool in_router = false;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
    {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';')
        {
            continue;
        }
        if (line.front() == '[' && line.back() == ']')
        {
            std::string sec = line.substr(1, line.size() - 2);
            in_device = sec == "device";
            in_auth = sec == "auth";
            in_router = sec == "router";
            cur = nullptr;
            if (sec.rfind("model:", 0) == 0)
            {
                cfg.models.push_back(ModelSpec{});
                cur = &cfg.models.back();
                cur->id = sec.substr(6);
            }
            continue;
        }

        size_t eq = line.find('=');
        if (eq == std::string::npos)
        {
            throw std::runtime_error("bad config line: " + line);
        }
        std::string k = trim(line.substr(0, eq));
        std::string v = trim(line.substr(eq + 1));

        if (in_router)
        {
            if (k == "host")
            {
                cfg.router.host = v;
            }
            else if (k == "port")
            {
                cfg.router.port = std::stoi(v);
            }
            else if (k == "startup_timeout_sec")
            {
                cfg.router.startup_timeout_sec = std::stoi(v);
            }
            else if (k == "stop_timeout_sec")
            {
                cfg.router.stop_timeout_sec = std::stoi(v);
            }
            else if (k == "log_dir")
            {
                cfg.router.log_dir = v;
            }
            else
            {
                throw std::runtime_error("unknown router key: " + k);
            }
            continue;
        }

        if (in_auth)
        {
            if (k == "enabled")
            {
                cfg.auth.enabled = truthy(v);
            }
            else if (k == "api_key_env")
            {
                cfg.auth.api_key_env = v;
            }
            else
            {
                throw std::runtime_error("unknown auth key: " + k);
            }
            continue;
        }

        if (in_device)
        {
            if (k == "vram_gb")
            {
                cfg.device.vram_gb = std::stod(v);
            }
            else if (k == "ram_gb")
            {
                cfg.device.ram_gb = std::stod(v);
            }
            else if (k == "reserve_vram_gb")
            {
                cfg.device.reserve_vram_gb = std::stod(v);
            }
            else if (k == "reserve_ram_gb")
            {
                cfg.device.reserve_ram_gb = std::stod(v);
            }
            continue;
        }

        if (cur == nullptr)
        {
            throw std::runtime_error("key outside section: " + k);
        }
        if (k == "backend")
        {
            if (v == "maya")
            {
                cur->backend = Backend::Maya;
            }
            else if (v == "llama")
            {
                cur->backend = Backend::LlamaCpp;
            }
            else if (v == "openvino")
            {
                cur->backend = Backend::OpenVino;
            }
            else if (v == "ovms")
            {
                cur->backend = Backend::Ovms;
            }
            else if (v == "external")
            {
                cur->backend = Backend::External;
            }
            else
            {
                throw std::runtime_error("unknown backend: " + v);
            }
        }
        else if (k == "command")
        {
            cur->command = v;
        }
        else if (k == "model_dir")
        {
            cur->model_dir = v;
        }
        else if (k == "ov_device")
        {
            cur->ov_device = v;
        }
        else if (k == "port")
        {
            cur->port = std::stoi(v);
        }
        else if (k == "health_path")
        {
            cur->health_path = v;
        }
        else if (k == "forward_path")
        {
            if (v.empty() || v[0] != '/')
            {
                throw std::runtime_error(
                    "forward_path must start with /: " + v);
            }
            cur->forward_path = v;
        }
        else if (k == "models_path")
        {
            if (v.empty() || v[0] != '/')
            {
                throw std::runtime_error(
                    "models_path must start with /: " + v);
            }
            cur->models_path = v;
        }
        else if (k == "ctx")
        {
            cur->ctx = std::stoi(v);
        }
        else if (k == "arc_budget")
        {
            cur->arc_budget = std::stoi(v);
        }
        else if (k == "arc_threshold")
        {
            cur->arc_threshold = std::stoi(v);
        }
        else if (k == "peak_vram_gb")
        {
            cur->peak_vram_gb = std::stod(v);
        }
        else if (k == "peak_ram_gb")
        {
            cur->peak_ram_gb = std::stod(v);
        }
        else if (k == "vision")
        {
            cur->vision = truthy(v);
        }
        else if (k == "warmup_tokens")
        {
            cur->warmup_tokens = std::stoi(v);
        }
        else if (k == "coexist")
        {
            std::istringstream ss(v);
            std::string item;
            while (std::getline(ss, item, ','))
            {
                std::string trimmed = trim(item);
                if (!trimmed.empty())
                {
                    cur->coexist.push_back(trimmed);
                }
            }
        }
        else
        {
            throw std::runtime_error("unknown key: " + k);
        }
    }
    return cfg;
}

bool authorize(const Config& cfg, const std::string& presented_key,
               const std::string& expected_key)
{
    if (!cfg.auth.enabled)
    {
        return true;
    }
    if (expected_key.empty() || presented_key.empty())
    {
        return false;
    }

    // Length-independent-ish comparison; personal-use scope only.
    std::size_t diff = presented_key.size() ^ expected_key.size();
    std::size_t n = presented_key.size() < expected_key.size()
                        ? presented_key.size()
                        : expected_key.size();
    for (std::size_t i = 0; i < n; ++i)
    {
        diff |= static_cast<size_t>(
                    static_cast<unsigned char>(presented_key[i])) ^
                static_cast<size_t>(
                    static_cast<unsigned char>(expected_key[i]));
    }
    return diff == 0;
}

} // namespace router
