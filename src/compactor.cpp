#include "router/compactor.hpp"
#include <algorithm>

namespace router
{

int estimateTokens(const std::string& text)
{
    // Conservative heuristic: ~2 bytes/token for mixed JP/EN/code.
    // Calibrate per model; the guard errs on the safe side.
    return static_cast<int>((text.size() + 1) / 2);
}

int estimatePayload(const std::vector<Message>& msgs,
                    const std::string& tools_json)
{
    // long is 32-bit on Windows (MSVC/icx-cl); use 64-bit.
    long long total = estimateTokens(tools_json);
    for (const auto& m : msgs)
    {
        total += estimateTokens(m.role) + estimateTokens(m.content) +
                 estimateTokens(m.tool_calls_json) + 4;
    }
    return static_cast<int>(total);
}

CompactResult compact(ArcStore& store, std::vector<Message> msgs,
                      const std::string& tools_json,
                      const CompactOptions& opt)
{
    CompactResult r;
    r.before_tokens = estimatePayload(msgs, tools_json);

    for (auto& m : msgs)
    {
        if (m.has_image && !opt.vision)
        {
            if (opt.reject_images)
            {
                r.error = "image input while vision is disabled";
                r.messages = msgs;
                r.after_tokens = r.before_tokens;
                return r;
            }
            m.has_image = false; // strip, keep text
        }
    }

    if (r.before_tokens <= opt.budget_tokens)
    {
        r.ok = true;
        r.messages = msgs;
        r.after_tokens = r.before_tokens;
        return r;
    }
    r.trigger = r.before_tokens > opt.threshold_tokens ? "over_128k"
                                                       : "physical_budget";

    // Old messages are bundled into ARC entries; recent ones stay.
    // Small messages are bundled too (the 2026-12-31 stall cause was
    // hundreds of small messages escaping compaction).
    size_t split = msgs.size() > opt.keep_recent
                       ? msgs.size() - opt.keep_recent
                       : 0;
    std::vector<Message> out;
    const std::string header =
        "Earlier context is stored in ARC. Cite arc:N to recall; "
        "previews are not authoritative.\n";
    std::string bundle;
    auto flush = [&]()
    {
        if (bundle.empty())
        {
            return;
        }
        auto put = store.put("bundle", bundle);
        if (put.ok)
        {
            r.stored++;
            auto e = store.get(put.id);
            // Do not replace if the citation is not shorter.
            std::string cite = e ? citation(*e) : "";
            out.push_back({"system",
                           (out.empty() ? header : "") +
                               (cite.size() < bundle.size() ? cite : bundle),
                           "",
                           false});
        }
        else
        {
            // Secret or collision: omit body, keep an explicit marker.
            out.push_back({"system",
                           "[ARC omitted: " + put.error + "]",
                           "",
                           false});
        }
        bundle.clear();
    };

    for (size_t i = 0; i < split; i++)
    {
        bundle += "## " + msgs[i].role + "\n" + msgs[i].content + "\n";
        if (!msgs[i].tool_calls_json.empty())
        {
            bundle += msgs[i].tool_calls_json + "\n";
        }
        if (bundle.size() > 6000)
        {
            flush();
        }
    }
    flush();

    for (size_t i = split; i < msgs.size(); i++)
    {
        out.push_back(msgs[i]);
    }

    r.messages = out;
    r.after_tokens = estimatePayload(out, tools_json);
    if (r.after_tokens > opt.budget_tokens)
    {
        // Final guard: refuse explicitly instead of overflowing.
        r.error = "payload still exceeds budget after compaction";
        return r;
    }
    r.ok = true;
    return r;
}

} // namespace router
