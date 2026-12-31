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
    External
};

struct ModelSpec
{
    std::string id;
    Backend backend = Backend::LlamaCpp;
    std::string command;        // supplied by config; never guessed here
    // Working directory for the backend process. Batch
    // launchers such as START-MAYA.bat commonly resolve
    // their own files relative to the current directory, so
    // inheriting the router's directory (for example C:\ai)
    // makes them fail. Empty means: derive it from the
    // command when the command is a .bat/.cmd file given
    // with a directory part (C:\ai\maya\START-MAYA.bat runs
    // in C:\ai\maya); otherwise inherit the router's
    // directory, which llama.cpp examples rely on for
    // relative model paths. A relative working_dir is
    // resolved from the router's directory.
    std::string working_dir;
    int port = 0;
    std::string health_path = "/health";
    // Chat endpoint on the backend itself. Maya and llama.cpp
    // both use the OpenAI-compatible /v1 paths.
    std::string forward_path = "/v1/chat/completions";
    std::string models_path = "/v1/models";
    // When true, the id reported by models_path must match
    // this model's id. Use it for same-port exclusive
    // llama.cpp models started with --alias <id>, so a
    // sibling already serving the port is an explicit error
    // instead of silently receiving the request. Default
    // false: llama.cpp without --alias reports the model
    // file path, which would never match.
    bool identity_check = false;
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
// example Gemma 4 E4B and 12B on one llama.cpp port) are fine:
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
