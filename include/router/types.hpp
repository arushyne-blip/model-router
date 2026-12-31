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
    Ovms, // OpenVINO Model Server (external ovms.exe process)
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
    // Chat endpoint on the backend itself. Most backends use
    // /v1/chat/completions; OVMS serves its OpenAI-compatible
    // API under /v3 (newer releases also answer /v1, but /v3
    // is the documented path), so OVMS models set
    // forward_path = /v3/chat/completions and
    // models_path = /v3/models in config.
    std::string forward_path = "/v1/chat/completions";
    std::string models_path = "/v1/models";
    // Physical context. On Intel Arc the KV buffer is
    // allocated at a fixed size for ctx and cannot be resized
    // per request, so raising ctx grows that fixed buffer
    // (restart + VRAM check), and lowering arc_budget does
    // not shrink it.
    int ctx = 65536;
    int arc_budget = 40960; // compaction target, not hard limit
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

// Router entrance itself. Backends listen on their own ports;
// clients talk to this one. Same-port exclusive models (for
// example Gemma 4 E4B and 12B on one OpenVINO port) are fine:
// switching stops the loaded one and waits for the port to be
// released before starting the next.
struct RouterSpec
{
    std::string host = "127.0.0.1";
    int port = 8090;
    int startup_timeout_sec = 600; // Maya on HDD can take minutes
    int stop_timeout_sec = 30;
    std::string log_dir = "logs"; // backend logs; "" = inherit console
};

struct DeviceBudget
{
    double vram_gb = 12;  // e.g. Intel Arc B580
    double ram_gb = 48;
    double reserve_vram_gb = 1;
    double reserve_ram_gb = 4;
};

} // namespace router
