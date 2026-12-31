#include "router/openai.hpp"
#include "router/json.hpp"
#include <exception>
#include <new>
#include <stdexcept>

namespace router
{
namespace
{

std::string jsonEscape(const std::string& text)
{
    JsonCodec codec;
    return codec.escape(text);
}

std::string stringField(const Json& object, const std::string& key)
{
    const Json* value = object.find(key);
    if (value == nullptr || value->type != Json::Type::String)
    {
        return "";
    }
    return value->text;
}

ChatMessage parseMessage(const Json& item)
{
    if (item.type != Json::Type::Object)
    {
        throw std::runtime_error("message must be an object");
    }
    ChatMessage message;
    message.role = stringField(item, "role");
    if (message.role.empty())
    {
        throw std::runtime_error("message role is required");
    }
    const Json* content = item.find("content");
    if (content == nullptr || content->type == Json::Type::Null)
    {
        message.content = "";
    }
    else if (content->type == Json::Type::String)
    {
        message.content = content->text;
    }
    else if (content->type == Json::Type::Array)
    {
        // Content parts: keep text parts, flag image parts so the
        // backend can refuse them explicitly while vision is off.
        for (const Json& part : content->items)
        {
            std::string type = stringField(part, "type");
            if (type == "text")
            {
                message.content += stringField(part, "text");
            }
            else if (type == "image_url" || type == "input_image")
            {
                message.has_image = true;
            }
            else
            {
                throw std::runtime_error("unsupported content part: " +
                                         type);
            }
        }
    }
    else
    {
        throw std::runtime_error("message content must be string or array");
    }
    return message;
}

} // namespace

bool OpenAiCodec::parseChatRequest(const std::string& json,
                                   ChatRequest& request,
                                   std::string& error) const
{
    try
    {
        request = parseChatRequestInternal(json);
        error.clear();
        return true;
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

ChatRequest OpenAiCodec::parseChatRequestInternal(
    const std::string& json) const
{
    JsonCodec codec;
    Json root;
    std::string parse_error;
    if (!codec.parse(json, root, parse_error))
    {
        throw std::runtime_error(parse_error);
    }
    if (root.type != Json::Type::Object)
    {
        throw std::runtime_error("request must be a JSON object");
    }
    ChatRequest request;
    request.model = stringField(root, "model");
    const Json* messages = root.find("messages");
    if (messages == nullptr || messages->type != Json::Type::Array ||
        messages->items.empty())
    {
        throw std::runtime_error("messages array is required");
    }
    for (const Json& item : messages->items)
    {
        request.messages.push_back(parseMessage(item));
    }
    const Json* max_tokens = root.find("max_tokens");
    if (max_tokens == nullptr)
    {
        max_tokens = root.find("max_completion_tokens");
    }
    if (max_tokens != nullptr && max_tokens->type == Json::Type::Number)
    {
        request.max_tokens = static_cast<int>(max_tokens->number);
    }
    const Json* temperature = root.find("temperature");
    if (temperature != nullptr &&
        temperature->type == Json::Type::Number)
    {
        request.temperature = temperature->number;
    }
    const Json* top_p = root.find("top_p");
    if (top_p != nullptr && top_p->type == Json::Type::Number)
    {
        request.top_p = top_p->number;
    }
    const Json* stream = root.find("stream");
    if (stream != nullptr && stream->type == Json::Type::Bool)
    {
        request.stream = stream->boolean;
    }
    return request;
}

std::string OpenAiCodec::chatCompletionJson(
    const std::string& model, const std::string& content,
    const std::string& finish_reason) const
{
    return "{\"id\":\"chatcmpl-openvino\",\"object\":"
           "\"chat.completion\",\"model\":" +
           jsonEscape(model) +
           ",\"choices\":[{\"index\":0,\"message\":{\"role\":"
           "\"assistant\",\"content\":" +
           jsonEscape(content) + "},\"finish_reason\":" +
           jsonEscape(finish_reason) + "}]}";
}

std::string OpenAiCodec::chatChunkJson(
    const std::string& model, const std::string& content,
    const std::string& finish_reason) const
{
    std::string finish = "null";
    if (!finish_reason.empty())
    {
        finish = jsonEscape(finish_reason);
    }
    return "{\"id\":\"chatcmpl-openvino\",\"object\":"
           "\"chat.completion.chunk\",\"model\":" +
           jsonEscape(model) +
           ",\"choices\":[{\"index\":0,\"delta\":{\"content\":" +
           jsonEscape(content) + "},\"finish_reason\":" + finish + "}]}";
}

std::string OpenAiCodec::modelsJson(const std::string& model) const
{
    return "{\"object\":\"list\",\"data\":[{\"id\":" + jsonEscape(model) +
           ",\"object\":\"model\",\"owned_by\":\"model-router\"}]}";
}

std::string OpenAiCodec::healthJson(bool loaded,
                                    const std::string& model) const
{
    return std::string("{\"status\":") +
           (loaded ? "\"ok\"" : "\"not_loaded\"") +
           ",\"backend\":\"openvino\",\"model\":" + jsonEscape(model) +
           "}";
}

std::string OpenAiCodec::errorJson(const std::string& message,
                                   const std::string& type,
                                   const std::string& code) const
{
    return "{\"error\":{\"message\":" + jsonEscape(message) +
           ",\"type\":" + jsonEscape(type) +
           ",\"code\":" + jsonEscape(code) + "}}";
}

} // namespace router
