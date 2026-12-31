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
    int budget_tokens = 40960;     // physical prompt budget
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
    std::string trigger; // "" | "physical_budget" | "over_128k"
    size_t stored = 0;
    // When compaction ran: messages[0..system_messages) are ARC
    // citation system messages, the last kept_recent entries are
    // the untouched recent suffix. Callers that forward the
    // original JSON keep the suffix objects verbatim (tool_call_id
    // and friends survive) and prepend system_messages.
    std::vector<std::string> system_messages;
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
