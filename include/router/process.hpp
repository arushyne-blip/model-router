#pragma once
#include "router/backend.hpp"
#include <map>
#include <mutex>
#include <string>

namespace router
{

// Working directory the backend process will start in.
// spec.working_dir wins when set. Otherwise, a .bat/.cmd
// command given with a directory part runs in that
// directory (START-MAYA.bat expects its own folder);
// anything else returns "" and inherits the router's
// directory. Exposed for tests and --check output.
std::string backendWorkingDir(const ModelSpec& spec);

// BackendProcess implementation: starts the config command as a
// child process (cmd.exe /C on Windows so .bat launchers work,
// /bin/sh -c on Linux), waits for its health endpoint, and stops
// the whole process tree on eviction (Job Object on Windows,
// process group on Linux).
//
// Same-port exclusive models (for example Gemma 4 E4B and 12B,
// both on port 8084) need no port change: stop() waits until
// the process tree is gone and the port refuses connections
// before start() of the next model runs.
//
// A backend that is already healthy before start() is adopted,
// not duplicated. For models with identity_check = true
// (same-port exclusive llama.cpp models started with
// --alias <id>) the model id reported by models_path
// (/v1/models) must match; a mismatch is an explicit error
// instead of silently forwarding to the wrong model on the
// same port. Adopted processes are not killed by stop() (the
// router did not start them); they are only marked unloaded,
// except that an adopted same-port process will block the next
// model with the mismatch error above.
//
// Exceptions are contained inside this class; callers receive a
// bool and an error string. Allocation failure terminates.
class ProcessBackend : public BackendProcess
{
public:
    ProcessBackend(std::string log_dir, int startup_timeout_sec,
                   int stop_timeout_sec);
    ~ProcessBackend() override;

    bool start(const ModelSpec& spec, std::string& error) override;
    bool stop(const ModelSpec& spec, std::string& error) override;
    bool healthy(const ModelSpec& spec) override;
    bool warmup(const ModelSpec& spec, std::string& error) override;

    // Stops every process this router started (shutdown path).
    void stopAll();
    bool startedByRouter(const std::string& id) const;

private:
    struct Child;
    bool startInternal(const ModelSpec& spec, std::string& error);
    bool stopInternal(const ModelSpec& spec, std::string& error);
    bool waitHealthy(const ModelSpec& spec, std::string& error);
    bool identityMatches(const ModelSpec& spec,
                         std::string& reported) const;
    bool processExited(const std::string& id) const;

    std::string log_dir_;
    int startup_timeout_sec_;
    int stop_timeout_sec_;
    mutable std::mutex mutex_;
    std::map<std::string, Child*> children_; // owned, deleted on stop
};

} // namespace router
