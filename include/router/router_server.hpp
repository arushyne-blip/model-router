#pragma once
#include "router/arc.hpp"
#include "router/backend.hpp"
#include "router/config.hpp"
#include "router/http.hpp"
#include "router/switcher.hpp"
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace router
{

// Forwarding to one loaded backend. The real implementation
// speaks HTTP to 127.0.0.1:spec.port; tests substitute a fake.
class Forwarder
{
public:
    virtual ~Forwarder();
    // on_head returns true to stream the body through on_chunk.
    virtual bool forward(
        const ModelSpec& spec, const std::string& body,
        const std::function<bool(int, const std::string&)>& on_head,
        const std::function<bool(const std::string&)>& on_chunk,
        HttpClientResult& result) = 0;
};

class HttpForwarder : public Forwarder
{
public:
    bool forward(
        const ModelSpec& spec, const std::string& body,
        const std::function<bool(int, const std::string&)>& on_head,
        const std::function<bool(const std::string&)>& on_chunk,
        HttpClientResult& result) override;
};

struct RouterResponse
{
    int status = 200;
    std::string content_type = "application/json";
    std::string body; // empty when streamed
    bool streamed = false;
    int retry_after_sec = 0;
};

// The resident router core behind the HTTP entrance:
//
//   GET  /health               router + loaded/pending state
//   GET  /v1/models            configured models
//   POST /v1/chat/completions  switch by model name, compact,
//                              forward (streaming passes through)
//   GET  /arc/stats            ARC entry count
//   GET  /arc/search?q=...     ARC search (ids only)
//   GET  /arc/recall/<id>      ARC recall (capped)
//
// Switching follows the confirmed spec: last caller wins, a
// generation is never interrupted (competing request gets a
// reasoned 503 and is recorded as pending), budget refusal is
// a 503 instead of OOM, and only explicit coexist pairs stay
// loaded. The pending switch is driven by that caller's next
// request, not proactively after the generation ends: the
// pending request already returned 503, and proactively
// evicting the just-used model for it made client retries of
// two exclusive models repeat start/stop (2026-12-31). A
// fresh request for the loaded model cancels pending.
// Same-port exclusive models need no port change: eviction
// stops the loaded backend and waits for the port to be
// released before the next one starts.
//
// Auth is optional and disabled by default; when enabled the
// key comes from the environment variable named in config and
// is required on /v1/* and /arc/* (health stays open).
//
// Exceptions are contained inside this class; allocation
// failure terminates. Audit lines go to stderr and never
// contain message bodies or secrets.
class RouterCore
{
public:
    RouterCore(Config config, BackendProcess& backend,
               Forwarder& forwarder, std::string expected_key);
    ~RouterCore();

    RouterResponse handle(
        const HttpRequest& request,
        const std::function<bool(int, const std::string&)>& on_head,
        const std::function<bool(const std::string&)>& on_chunk);

    // Stops backends this router started (shutdown path).
    void shutdown();

private:
    RouterResponse handleInternal(
        const HttpRequest& request,
        const std::function<bool(int, const std::string&)>& on_head,
        const std::function<bool(const std::string&)>& on_chunk);
    RouterResponse handleChat(
        const HttpRequest& request,
        const std::function<bool(int, const std::string&)>& on_head,
        const std::function<bool(const std::string&)>& on_chunk);
    RouterResponse errorResponse(int status,
                                 const std::string& message,
                                 const std::string& code,
                                 int retry_after_sec = 0) const;
    bool authorized(const HttpRequest& request) const;
    const ModelSpec* findModel(const std::string& id) const;
    // Ensures the target backend is loaded, evicting idle
    // non-coexist models. Returns "" on success.
    std::string ensureLoaded(const ModelSpec& spec, int& status);

    Config config_;
    BackendProcess& backend_;
    Forwarder& forwarder_;
    std::string expected_key_;
    Switcher switcher_;
    MemoryArcStore arc_;
    std::mutex switch_mutex_; // serializes switch decisions
    std::map<std::string, bool> loaded_;
    std::atomic<bool> stopping_{false};
};

} // namespace router
