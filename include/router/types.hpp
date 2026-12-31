#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace router
{

enum class Backend
{
    Maya,
    LlamaCpp,
    OpenVino,
    External
};

struct ModelSpec
{
    std::string id;
    Backend backend = Backend::LlamaCpp;
    std::string command;        // supplied by config; never guessed here
    std::string model_dir;      // OpenVINO IR model folder (openvino)
    std::string ov_device = "GPU"; // OpenVINO device name (openvino)
    int port = 0;
    std::string health_path = "/health";
    int ctx = 65536;            // physical context
    int arc_budget = 40960;     // prompt budget after compaction
    int arc_threshold = 131072; // >128K triggers full compaction
    double peak_vram_gb = 0;    // calibrated measured peak; 0 = uncalibrated
    double peak_ram_gb = 0;
    bool vision = false;        // omit image analysis by default
    int warmup_tokens = 0;      // 0 = arc_budget + generation allowance
    std::vector<std::string> coexist; // models allowed to stay loaded
};

struct AuthSpec
{
    bool enabled = false; // standard: disabled (personal use assumed)
    // Name of the environment variable holding the API key.
    // The key value itself is never written in config files.
    std::string api_key_env = "MODEL_ROUTER_API_KEY";
};

struct DeviceBudget
{
    double vram_gb = 12;  // e.g. Intel Arc B580
    double ram_gb = 48;
    double reserve_vram_gb = 1;
    double reserve_ram_gb = 4;
};

} // namespace router
