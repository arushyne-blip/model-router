#pragma once
#include "router/arc.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace router
{

struct Message
{
    std::string role;
    std::string content;
    std::string tool_calls_json; // counted and compactable, like content
    bool has_image = false;
};

struct CompactOptions
{
    // Compaction target for the prompt. This is not the hard
    // limit: fixed overhead that cannot be compacted (tool
    // definitions, the leading system/developer prompt) may
    // exceed it on its own, as VS Code Copilot does even for a
    // one-word user message. Refusing then would reject every
    // request, so refusal uses hard_limit_tokens instead.
    int budget_tokens = 40960;
    // Hard prompt limit, normally ctx minus a small generation
    // allowance. 0 means "same as budget_tokens".
    int hard_limit_tokens = 0;
    int threshold_tokens = 131072; // >128K: full compaction
    size_t keep_recent = 6;
    bool vision = false;       // omit images unless enabled
    bool reject_images = true; // explicit error vs strip
};

struct CompactResult
{
    bool ok = false;
    std::vector<Message> messages;
    int before_tokens = 0;
    int after_tokens = 0;
    // Breakdown for logs and refusal messages: tool definitions
    // and the leading system/developer prompt are fixed overhead
    // (never dropped, never bundled into ARC).
    int tools_tokens = 0;
    int fixed_tokens = 0; // tools + leading system/developer
    int budget_tokens = 0;
    int hard_limit_tokens = 0;
    std::string trigger; // "" | "physical_budget" | "over_128k"
    size_t stored = 0;
    // When compaction ran, the forwarded messages are: the first
    // kept_prefix originals (leading system/developer, verbatim),
    // then ARC citation system messages, then the last
    // kept_recent originals (untouched recent suffix). Callers
    // that forward the original JSON keep prefix and suffix
    // objects verbatim (tool_call_id and friends survive).
    std::vector<std::string> system_messages;
    size_t kept_prefix = 0;
    size_t kept_recent = 0;
    std::string error; // explicit, never send overflow silently
};

// Rough token estimate. The final guard counts the whole serialized
// payload (messages + tool definitions), not message bodies only.
int estimateTokens(const std::string& text);
int estimatePayload(const std::vector<Message>& msgs,
                    const std::string& tools_json);

CompactResult compact(ArcStore& store, std::vector<Message> msgs,
                      const std::string& tools_json,
                      const CompactOptions& opt);

} // namespace router
