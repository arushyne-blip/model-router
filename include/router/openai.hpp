#pragma once
#include <string>
#include <vector>

namespace router
{

struct ChatMessage
{
    std::string role;
    std::string content;
    bool has_image = false;
};

// Subset of an OpenAI-compatible chat completion request that this
// project handles. Unknown fields are ignored on purpose; fields we
// cannot honour (for example images while vision is omitted) are
// reported as explicit errors by the backend instead of being
// dropped silently.
struct ChatRequest
{
    std::string model;
    std::vector<ChatMessage> messages;
    int max_tokens = -1;      // -1: not specified
    double temperature = -1;  // -1: not specified
    double top_p = -1;        // -1: not specified
    bool stream = false;
};

// JSON conversion for the OpenAI-compatible surface. Parsing
// exceptions are contained inside this class; callers receive a bool
// and an error string. Allocation failure is not converted to a
// parse error; it is allowed to terminate.
class OpenAiCodec
{
public:
    bool parseChatRequest(const std::string& json, ChatRequest& request,
                          std::string& error) const;
    std::string chatCompletionJson(const std::string& model,
                                   const std::string& content,
                                   const std::string& finish_reason) const;
    std::string chatChunkJson(const std::string& model,
                              const std::string& content,
                              const std::string& finish_reason) const;
    std::string modelsJson(const std::string& model) const;
    std::string healthJson(bool loaded, const std::string& model) const;
    std::string errorJson(const std::string& message,
                          const std::string& type,
                          const std::string& code) const;

private:
    ChatRequest parseChatRequestInternal(const std::string& json) const;
};

} // namespace router
