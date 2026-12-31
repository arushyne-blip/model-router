#include "router/openvino_backend.hpp"
#include <chrono>
#include <exception>
#include <iostream>
#include <new>
#include <utility>

namespace router
{
namespace
{

// One flushed line per event, counts only (never prompt or
// response bodies). The backend's stdout/stderr go to a log
// file, not a terminal, so unflushed output is lost when the
// process is terminated or crashes -- on the B580 machine
// that left a 0-byte log with no trace of the request.
void logLine(const std::string& line)
{
    std::cerr << "[openvino-backend] " << line << std::endl;
}

} // namespace

TextEngine::~TextEngine()
{
}

OpenVinoBackend::OpenVinoBackend(std::string model_id,
                                 std::unique_ptr<TextEngine> engine)
    : model_id_(std::move(model_id)), engine_(std::move(engine))
{
}

OpenVinoBackend::~OpenVinoBackend()
{
}

bool OpenVinoBackend::load(const std::string& model_dir,
                           const std::string& device,
                           std::string& error)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (engine_ == nullptr)
    {
        error = "no engine";
        return false;
    }
    logLine("loading model=" + model_id_ + " dir=" + model_dir +
            " device=" + device);
    try
    {
        bool ok = engine_->load(model_dir, device, error);
        if (ok)
        {
            logLine("loaded model=" + model_id_ +
                    " device=" + device);
        }
        else
        {
            logLine("load failed model=" + model_id_ +
                    " error=" + error);
        }
        return ok;
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        logLine("load failed model=" + model_id_ +
                " error=" + error);
        return false;
    }
}

bool OpenVinoBackend::loaded() const
{
    return engine_ != nullptr && engine_->loaded();
}

const std::string& OpenVinoBackend::modelId() const
{
    return model_id_;
}

int OpenVinoBackend::handleHealth(std::string& response_json) const
{
    response_json = codec_.healthJson(loaded(), model_id_);
    if (loaded())
    {
        return 200;
    }
    else
    {
        return 503;
    }
}

int OpenVinoBackend::handleModels(std::string& response_json) const
{
    response_json = codec_.modelsJson(model_id_);
    return 200;
}

int OpenVinoBackend::handleChat(const std::string& request_json,
                                std::string& response_json)
{
    return handleChatInternal(request_json, nullptr, false,
                              response_json);
}

int OpenVinoBackend::handleChatStream(
    const std::string& request_json,
    const std::function<bool(const std::string&)>& on_chunk,
    std::string& response_json)
{
    return handleChatInternal(request_json, on_chunk, true,
                              response_json);
}

int OpenVinoBackend::handleChatInternal(
    const std::string& request_json,
    const std::function<bool(const std::string&)>& on_chunk,
    bool streaming, std::string& response_json)
{
    ChatRequest request;
    std::string error;
    if (!codec_.parseChatRequest(request_json, request, error))
    {
        logLine("bad request model=" + model_id_ +
                " error=" + error);
        response_json = codec_.errorJson(error, "invalid_request_error",
                                         "invalid_json");
        return 400;
    }
    if (!request.model.empty() && request.model != model_id_)
    {
        logLine("wrong model requested=" + request.model +
                " served=" + model_id_);
        response_json = codec_.errorJson(
            "model not served by this backend: " + request.model,
            "invalid_request_error", "model_not_found");
        return 404;
    }
    for (const ChatMessage& message : request.messages)
    {
        if (message.has_image)
        {
            // Vision is omitted for this backend; refuse explicitly
            // instead of dropping the image silently.
            logLine("image refused model=" + model_id_ +
                    " (vision omitted)");
            response_json = codec_.errorJson(
                "image input is not supported by this backend "
                "(vision omitted)",
                "invalid_request_error", "vision_omitted");
            return 400;
        }
    }
    if (!loaded())
    {
        logLine("chat refused model=" + model_id_ +
                " (not loaded)");
        response_json = codec_.errorJson(
            "model is not loaded", "server_error", "model_not_loaded");
        return 503;
    }

    GenerationParams params;
    if (request.max_tokens > 0)
    {
        params.max_new_tokens = request.max_tokens;
    }
    params.temperature = request.temperature;
    params.top_p = request.top_p;

    size_t prompt_chars = 0;
    for (const ChatMessage& message : request.messages)
    {
        prompt_chars += message.content.size();
    }
    logLine("generate start model=" + model_id_ +
            " messages=" +
            std::to_string(request.messages.size()) +
            " prompt_chars=" + std::to_string(prompt_chars) +
            " max_new_tokens=" +
            std::to_string(params.max_new_tokens) +
            " stream=" + (streaming ? "true" : "false"));

    std::lock_guard<std::mutex> lock(mutex_);
    auto started = std::chrono::steady_clock::now();
    try
    {
        size_t streamed_chars = 0;
        std::function<bool(const std::string&)> on_token = nullptr;
        if (streaming)
        {
            on_token = [this, &on_chunk,
                        &streamed_chars](const std::string& piece)
            {
                if (piece.empty())
                {
                    return true;
                }
                streamed_chars += piece.size();
                std::string payload =
                    "data: " + codec_.chatChunkJson(model_id_, piece, "") +
                    "\n\n";
                return on_chunk(payload);
            };
        }
        GenerationResult result =
            engine_->generate(request.messages, params, on_token);
        long long elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started)
                .count();

        // A generation that produced nothing is a failure the
        // caller must see, not a silent empty 200: on the
        // B580 machine the GPU ran, its memory was freed, and
        // the client showed no output at all.
        bool empty = result.ok && result.text.empty() &&
                     streamed_chars == 0;
        if (!result.ok || empty)
        {
            std::string message = result.error;
            std::string code = "generation_failed";
            if (empty)
            {
                message =
                    "generation produced no output (empty text, "
                    "finish_reason=" +
                    result.finish_reason + ")";
                code = "generation_empty";
            }
            logLine("generate failed model=" + model_id_ +
                    " code=" + code + " error=" + message +
                    " elapsed_ms=" + std::to_string(elapsed_ms));
            response_json =
                codec_.errorJson(message, "server_error", code);
            if (streaming)
            {
                // The SSE head is already on the wire; the
                // error has to travel as a chunk, or the
                // client sees a stream that just ends.
                on_chunk("data: " + response_json + "\n\n");
                on_chunk("data: [DONE]\n\n");
            }
            return 503;
        }

        logLine("generate done model=" + model_id_ +
                " text_chars=" +
                std::to_string(result.text.size()) +
                " streamed_chars=" +
                std::to_string(streamed_chars) +
                " finish_reason=" + result.finish_reason +
                " elapsed_ms=" + std::to_string(elapsed_ms));
        if (streaming)
        {
            if (streamed_chars == 0 && !result.text.empty())
            {
                // The engine returned text without calling
                // the streamer; do not discard it.
                std::string payload =
                    "data: " +
                    codec_.chatChunkJson(model_id_, result.text,
                                         "") +
                    "\n\n";
                if (!on_chunk(payload))
                {
                    return 200;
                }
            }
            std::string payload =
                "data: " +
                codec_.chatChunkJson(model_id_, "", result.finish_reason) +
                "\n\n";
            if (!on_chunk(payload))
            {
                return 200;
            }
            on_chunk("data: [DONE]\n\n");
            response_json.clear();
            return 200;
        }
        else
        {
            response_json = codec_.chatCompletionJson(
                model_id_, result.text, result.finish_reason);
            return 200;
        }
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception& e)
    {
        logLine("generate exception model=" + model_id_ +
                " error=" + e.what());
        response_json =
            codec_.errorJson(e.what(), "server_error", "generation_failed");
        if (streaming)
        {
            on_chunk("data: " + response_json + "\n\n");
            on_chunk("data: [DONE]\n\n");
        }
        return 503;
    }
}

} // namespace router
