#pragma once
#include "router/types.hpp"
#include <string>
#include <vector>

namespace router
{

// INI-like config, no external dependencies:
//   [router] host=127.0.0.1 port=8090 ...
//   [device] vram_gb=12 ...
//   [auth] enabled=false api_key_env=MODEL_ROUTER_API_KEY
//   [model:ID] backend=maya|llama|external command=...
//              working_dir=... port=...
struct Config
{
    RouterSpec router;
    DeviceBudget device;
    AuthSpec auth; // disabled by default
    std::vector<ModelSpec> models;
};

// Exceptions from parsing are contained inside this class. Callers
// receive a bool and an error string instead. Allocation failure is
// not converted to a parse error; it is allowed to terminate.
class ConfigParser
{
public:
    bool parse(const std::string& text, Config& config,
               std::string& error) const;

private:
    Config parseInternal(const std::string& text) const;
};

// True when auth is disabled. When enabled, requires a non-empty
// expected key (read from auth.api_key_env by the caller) matching
// the presented key. Not tested for multi-user / external exposure:
// personal use is assumed (see README limitations).
bool authorize(const Config& cfg, const std::string& presented_key,
               const std::string& expected_key);

} // namespace router
