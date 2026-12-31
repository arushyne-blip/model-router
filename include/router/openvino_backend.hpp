#pragma once
#include "router/openai.hpp"
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace router
{

struct GenerationParams
{
    int max_new_tokens = 1024;
    double temperature = -1; // -1: engine default
    double top_p = -1;       // -1: engine default
};

struct GenerationResult
{
    bool ok = false;
    std::string text;
    std::string finish_reason = "stop";
    std::string error;
};

// Text generation engine behind the OpenAI-compatible surface. The
// real implementation uses OpenVINO GenAI (LLMPipeline) and is only
// compiled when MODEL_ROUTER_OPENVINO=ON; without it, load() fails
// with an explicit reason. Tests substitute a fake engine, so the
// OpenAI-compatible conversion is verified without any model file.
//
// Ownership is single and explicit: OpenVinoBackend owns one engine
// through std::unique_ptr. No shared ownership is needed.
class TextEngine
{
public:
    virtual ~TextEngine();
    // model_dir holds a model converted to OpenVINO IR format
    // (for example a Gemma 4 INT4 conversion). device is the
    // OpenVINO device name, "GPU" for the B580.
    virtual bool load(const std::string& model_dir,
                      const std::string& device,
                      std::string& error) = 0;
    virtual bool loaded() const = 0;
    // on_token, when set, receives streamed text pieces. Returning
    // false asks the engine to stop generating.
    virtual GenerationResult generate(
        const std::vector<ChatMessage>& messages,
        const GenerationParams& params,
        const std::function<bool(const std::string&)>& on_token) = 0;
};

// Creates the real OpenVINO GenAI engine, or a stub that reports
// why it cannot load when built without OpenVINO GenAI.
std::unique_ptr<TextEngine> makeOpenVinoEngine();

// OpenAI-compatible backend for one small model. Maya stays the
// main backend for large models; this backend is for models that
// fit in VRAM after conversion to OpenVINO IR format.
//
// Generation is serialized with a mutex: one model, one generation
// at a time. Exceptions are contained inside this class and turned
// into OpenAI-style error JSON; allocation failure terminates.
class OpenVinoBackend
{
public:
    OpenVinoBackend(std::string model_id,
                    std::unique_ptr<TextEngine> engine);
    ~OpenVinoBackend();

    bool load(const std::string& model_dir, const std::string& device,
              std::string& error);
    bool loaded() const;
    const std::string& modelId() const;

    // Each handler returns an HTTP status code and fills the JSON
    // response body.
    int handleHealth(std::string& response_json) const;
    int handleModels(std::string& response_json) const;
    int handleChat(const std::string& request_json,
                   std::string& response_json);
    // Streaming variant: on_chunk receives SSE payloads
    // ("data: {...}\n\n", ending with "data: [DONE]\n\n").
    // Returns the HTTP status; on error response_json holds the
    // error body and no chunks are sent.
    int handleChatStream(const std::string& request_json,
                         const std::function<bool(const std::string&)>& on_chunk,
                         std::string& response_json);

private:
    int handleChatInternal(const std::string& request_json,
                           const std::function<bool(const std::string&)>& on_chunk,
                           bool streaming,
                           std::string& response_json);
    std::string model_id_;
    std::unique_ptr<TextEngine> engine_;
    OpenAiCodec codec_;
    std::mutex mutex_;
};

} // namespace router
