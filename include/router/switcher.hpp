#pragma once
#include "router/types.hpp"
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace router
{

// Switching arbitration, same idea as the Jetson router:
// last caller wins, never interrupt a generation, record the
// competing caller as pending, refuse with a reasoned 503
// instead of OOM. The pending switch is driven by that
// caller's next request, never proactively after a generation
// ends: the pending request already returned 503, and
// proactively evicting the just-used model for it made client
// retries ping-pong start/stop between exclusive models.
enum class Decision
{
    Forward,         // already loaded
    StartAndForward, // evict idle others, start target, forward
    Busy503,         // another model is generating; do not interrupt
    Budget503,       // calibrated peak does not fit the device
    UnknownModel
};

struct SwitchResult
{
    Decision decision;
    std::vector<std::string> evict; // idle models to stop first
    std::string reason;
};

class Switcher
{
public:
    Switcher(std::vector<ModelSpec> models, DeviceBudget budget);

    void markLoaded(const std::string& id);
    void markUnloaded(const std::string& id);
    void generationStarted(const std::string& id);
    void generationFinished(const std::string& id);
    bool busy(const std::string& id) const;
    const std::string& priority() const;
    const std::optional<std::string>& pending() const;

    SwitchResult request(const std::string& id);
    // Call after a generation finishes. Clears a pending
    // record once nothing is generating, without switching:
    // the pending caller retries and drives the switch.
    // Returns true when a pending record was cleared.
    bool expirePendingIfIdle();

private:
    bool fitsBudget(const ModelSpec& target,
                    const std::vector<std::string>& keep) const;
    std::map<std::string, ModelSpec> models_;
    std::set<std::string> loaded_;
    std::map<std::string, int> generations_;
    std::string priority_;               // last caller
    std::optional<std::string> pending_; // called while busy
    DeviceBudget budget_;
};

} // namespace router
