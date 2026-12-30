#pragma once
#include "router/types.hpp"
#include <string>

namespace router
{

// Process control is platform-specific (Windows on B580, Linux on
// Jetson). Implementations are added after checking the real Maya /
// llama.cpp commands on the target machine; do not guess flags here.
class BackendProcess
{
public:
    virtual ~BackendProcess();
    virtual bool start(const ModelSpec& spec, std::string& error) = 0;
    virtual bool stop(const ModelSpec& spec, std::string& error) = 0;
    virtual bool healthy(const ModelSpec& spec) = 0;
    // Warmup materializes KV + compute buffers at startup so a peak
    // that does not fit fails immediately, not hours later.
    virtual bool warmup(const ModelSpec& spec, std::string& error) = 0;
};

} // namespace router
