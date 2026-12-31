#include "router/compactor.hpp"
#include <algorithm>

namespace router
{
namespace
{

int messageTokens(const Message& m)
{
    // Role, content, tool_calls, plus chat-template overhead.
    return estimateTokens(m.role) + estimateTokens(m.content) +
           estimateTokens(m.tool_calls_json) + 8;
}

bool isFixedRole(const std::string& role)
{
    return role == "system" || role == "developer";
}

} // namespace

int estimateTokens(const std::string& text)
{
    // Calibrated heuristic, still on the safe side. The old
    // bytes/2 rule over-counted English/JSON/code roughly
    // twofold, so tool definitions plus a system prompt alone
    // blew the budget and even "hello" was refused (2026-12-31).
    // ASCII text and JSON run about 3.5-4 bytes/token; count 3.
    // Non-ASCII is mostly 3-byte UTF-8 (Japanese): about
    // 0.6-1 token/char; count 1.2 tokens/char (0.4/byte).
    long long ascii = 0;
    long long non_ascii = 0;
    for (char ch : text)
    {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x80)
        {
            ascii++;
        }
        else
        {
            non_ascii++;
        }
    }
    long long total = (ascii + 2) / 3 + (non_ascii * 2 + 4) / 5;
    return static_cast<int>(total);
}

int estimatePayload(const std::vector<Message>& msgs,
                    const std::string& tools_json)
{
    // long is 32-bit on Windows (MSVC/icx-cl); use 64-bit.
    long long total = estimateTokens(tools_json);
    for (const auto& m : msgs)
    {
        total += messageTokens(m);
    }
    return static_cast<int>(total);
}

CompactResult compact(ArcStore& store, std::vector<Message> msgs,
                      const std::string& tools_json,
                      const CompactOptions& opt)
{
    CompactResult r;
    r.before_tokens = estimatePayload(msgs, tools_json);
    r.tools_tokens = estimateTokens(tools_json);
    r.budget_tokens = opt.budget_tokens;
    r.hard_limit_tokens = opt.hard_limit_tokens > 0
                              ? opt.hard_limit_tokens
                              : opt.budget_tokens;
    if (r.hard_limit_tokens < r.budget_tokens)
    {
        r.hard_limit_tokens = r.budget_tokens;
    }

    // Leading system/developer messages are fixed overhead, like
    // the tool definitions: bundling them into ARC would throw
    // away the client's instructions, and dropping tools would
    // break tool calling. Neither is compacted, ever.
    size_t prefix = 0;
    while (prefix < msgs.size() && isFixedRole(msgs[prefix].role))
    {
        prefix++;
    }
    long long fixed = r.tools_tokens;
    for (size_t i = 0; i < prefix; i++)
    {
        fixed += messageTokens(msgs[i]);
    }
    r.fixed_tokens = static_cast<int>(fixed);
    r.kept_prefix = prefix;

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
        r.kept_recent = msgs.size() - prefix;
        return r;
    }
    r.trigger = r.before_tokens > opt.threshold_tokens ? "over_128k"
                                                       : "physical_budget";

    // Choose what to aim for. Normally the budget, so generation
    // keeps its room. But when fixed overhead alone exceeds the
    // budget, that target is unreachable no matter how much
    // history is bundled; sacrificing history for it only loses
    // context. Then the physical hard limit is the target, and
    // a payload already inside it passes untouched (the caller
    // clamps max_tokens to the room that is left).
    int target = opt.budget_tokens;
    if (r.fixed_tokens > opt.budget_tokens)
    {
        target = r.hard_limit_tokens;
        if (r.before_tokens <= r.hard_limit_tokens)
        {
            r.trigger = "fixed_overhead";
            r.ok = true;
            r.messages = msgs;
            r.after_tokens = r.before_tokens;
            r.kept_recent = msgs.size() - prefix;
            return r;
        }
    }

    // Old history is bundled into ARC entries; recent messages
    // stay. Small messages are bundled too (the 2026-12-31 stall
    // cause was hundreds of small messages escaping compaction).
    // If the recent suffix alone is too large, keep fewer of
    // them, down to the last message, instead of refusing.
    // The split never lands on a tool result whose tool_calls
    // were bundled away; it moves back to include the caller.
    size_t history = msgs.size() - prefix;
    size_t keep = (std::min)(opt.keep_recent, history);
    auto suffixTokens = [&](size_t kept) -> long long
    {
        long long total = 0;
        for (size_t i = msgs.size() - kept; i < msgs.size(); i++)
        {
            total += messageTokens(msgs[i]);
        }
        return total;
    };
    auto splitFor = [&](size_t kept) -> size_t
    {
        size_t split = msgs.size() - kept;
        while (split > prefix && split < msgs.size() &&
               msgs[split].role == "tool")
        {
            split--;
        }
        return split;
    };
    // Citation estimate: one short citation per ~6000 bundled
    // chars, plus the one-time header. Only for choosing keep;
    // the real after_tokens is measured below.
    auto estimatedAfter = [&](size_t kept) -> long long
    {
        size_t split = splitFor(kept);
        long long bundled_chars = 0;
        for (size_t i = prefix; i < split; i++)
        {
            bundled_chars += static_cast<long long>(
                msgs[i].content.size() +
                msgs[i].tool_calls_json.size() + 16);
        }
        long long citations = bundled_chars == 0
                                  ? 0
                                  : 60 + (bundled_chars / 6000 + 1) * 60;
        return fixed + citations +
               suffixTokens(msgs.size() - split);
    };
    while (keep > 1 && estimatedAfter(keep) > target)
    {
        keep--;
    }
    size_t split = splitFor(keep);

    std::vector<Message> out;
    for (size_t i = 0; i < prefix; i++)
    {
        out.push_back(msgs[i]);
    }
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
        std::string system_text;
        if (put.ok)
        {
            r.stored++;
            auto e = store.get(put.id);
            // Do not replace if the citation is not shorter.
            std::string cite = e ? citation(*e) : "";
            system_text = (r.system_messages.empty() ? header : "") +
                          (cite.size() < bundle.size() ? cite : bundle);
        }
        else
        {
            // Secret or collision: omit body, keep an explicit marker.
            system_text = "[ARC omitted: " + put.error + "]";
        }
        r.system_messages.push_back(system_text);
        out.push_back({"system", system_text, "", false});
        bundle.clear();
    };

    for (size_t i = prefix; i < split; i++)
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

    r.kept_recent = msgs.size() - split;
    for (size_t i = split; i < msgs.size(); i++)
    {
        out.push_back(msgs[i]);
    }

    r.messages = out;
    r.after_tokens = estimatePayload(out, tools_json);
    if (r.after_tokens > r.hard_limit_tokens)
    {
        // Final guard: refuse explicitly instead of overflowing,
        // with the numbers needed to act (raise ctx, or send
        // fewer tools / a shorter system prompt).
        r.error =
            "payload still exceeds context after compaction: "
            "estimated " +
            std::to_string(r.after_tokens) + " tokens (tools " +
            std::to_string(r.tools_tokens) + ", fixed overhead " +
            std::to_string(r.fixed_tokens) + ", budget " +
            std::to_string(r.budget_tokens) + ", hard limit " +
            std::to_string(r.hard_limit_tokens) +
            "); reduce tools/system prompt, or raise ctx "
            "(fixed KV buffer grows; restart and check VRAM)";
        return r;
    }
    r.ok = true;
    return r;
}

} // namespace router
