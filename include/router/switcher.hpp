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
// last caller wins, never interrupt a generation, defer via pending,
// refuse with a reasoned 503 instead of OOM.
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
    // Call after a generation finishes; returns pending model to switch to.
    std::optional<std::string> takePendingIfIdle();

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
