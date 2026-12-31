#include "router/config.hpp"
#include <cstdio>
#include <iostream>
#include <string>

namespace
{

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

} // namespace

// Skeleton entry point: loads config and prints the routing table.
// HTTP serving and backend process control land after target checks.
int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::cerr << "usage: model-router <config.ini>\n";
        return 2;
    }

    std::string text;
    if (!readConfigFile(argv[1], text))
    {
        std::cerr << "cannot open config\n";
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

    std::cout << "device vram=" << cfg.device.vram_gb
              << "GB ram=" << cfg.device.ram_gb << "GB"
              << " auth=" << (cfg.auth.enabled ? "on" : "off") << "\n";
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
    }
    return 0;
}
