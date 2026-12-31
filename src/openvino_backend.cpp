#include "router/openvino_backend.hpp"
#include <exception>
#include <new>
#include <utility>

namespace router
{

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
    try
    {
        return engine_->load(model_dir, device, error);
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception& e)
    {
        error = e.what();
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
        response_json = codec_.errorJson(error, "invalid_request_error",
                                         "invalid_json");
        return 400;
    }
    if (!request.model.empty() && request.model != model_id_)
    {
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
            response_json = codec_.errorJson(
                "image input is not supported by this backend "
                "(vision omitted)",
                "invalid_request_error", "vision_omitted");
            return 400;
        }
    }
    if (!loaded())
    {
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

    std::lock_guard<std::mutex> lock(mutex_);
    try
    {
        std::function<bool(const std::string&)> on_token = nullptr;
        if (streaming)
        {
            on_token = [this, &on_chunk](const std::string& piece)
            {
                if (piece.empty())
                {
                    return true;
                }
                std::string payload =
                    "data: " + codec_.chatChunkJson(model_id_, piece, "") +
                    "\n\n";
                return on_chunk(payload);
            };
        }
        GenerationResult result =
            engine_->generate(request.messages, params, on_token);
        if (!result.ok)
        {
            response_json = codec_.errorJson(result.error, "server_error",
                                             "generation_failed");
            return 503;
        }
        if (streaming)
        {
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
        response_json =
            codec_.errorJson(e.what(), "server_error", "generation_failed");
        return 503;
    }
}

} // namespace router
