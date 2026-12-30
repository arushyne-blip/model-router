#include "router/switcher.hpp"
#include <algorithm>
#include <utility>

namespace router
{

Switcher::Switcher(std::vector<ModelSpec> models, DeviceBudget budget)
    : budget_(budget)
{
    for (auto& model : models)
    {
        models_[model.id] = std::move(model);
    }
}

void Switcher::markLoaded(const std::string& id)
{
    loaded_.insert(id);
}

void Switcher::markUnloaded(const std::string& id)
{
    loaded_.erase(id);
    generations_.erase(id);
}

void Switcher::generationStarted(const std::string& id)
{
    generations_[id]++;
}

void Switcher::generationFinished(const std::string& id)
{
    if (generations_[id] > 0)
    {
        generations_[id]--;
    }
}

bool Switcher::busy(const std::string& id) const
{
    auto it = generations_.find(id);
    return it != generations_.end() && it->second > 0;
}

const std::string& Switcher::priority() const
{
    return priority_;
}

const std::optional<std::string>& Switcher::pending() const
{
    return pending_;
}

bool Switcher::fitsBudget(const ModelSpec& target,
                          const std::vector<std::string>& keep) const
{
    double vram = target.peak_vram_gb;
    double ram = target.peak_ram_gb;
    for (const auto& id : keep)
    {
        auto it = models_.find(id);
        if (it == models_.end())
        {
            continue;
        }
        vram += it->second.peak_vram_gb;
        ram += it->second.peak_ram_gb;
    }
    return vram + budget_.reserve_vram_gb <= budget_.vram_gb &&
           ram + budget_.reserve_ram_gb <= budget_.ram_gb;
}

SwitchResult Switcher::request(const std::string& id)
{
    auto it = models_.find(id);
    if (it == models_.end())
    {
        return {Decision::UnknownModel, {}, "unknown model: " + id};
    }
    const ModelSpec& target = it->second;
    priority_ = id; // last caller wins

    if (loaded_.count(id) != 0)
    {
        return {Decision::Forward, {}, ""};
    }

    // Which loaded models may stay? Only explicit coexist entries.
    std::vector<std::string> keep;
    std::vector<std::string> evict;
    for (const auto& other : loaded_)
    {
        bool may_stay = std::find(target.coexist.begin(),
                                  target.coexist.end(),
                                  other) != target.coexist.end();
        if (may_stay)
        {
            keep.push_back(other);
        }
        else
        {
            evict.push_back(other);
        }
    }

    if (!fitsBudget(target, keep))
    {
        return {Decision::Budget503,
                {},
                "calibrated peak exceeds device budget for " + id};
    }

    for (const auto& other : evict)
    {
        if (busy(other))
        {
            pending_ = id; // switch after generation finishes
            return {Decision::Busy503,
                    {},
                    other + " is generating; not interrupting"};
        }
    }
    pending_.reset();
    return {Decision::StartAndForward, evict, ""};
}

std::optional<std::string> Switcher::takePendingIfIdle()
{
    if (!pending_)
    {
        return std::nullopt;
    }
    for (const auto& id : loaded_)
    {
        if (busy(id))
        {
            return std::nullopt;
        }
    }
    auto pending = pending_;
    pending_.reset();
    return pending;
}

} // namespace router
