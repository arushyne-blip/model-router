#include "router/openai.hpp"
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>

namespace router
{
namespace
{

// Minimal JSON value, enough for OpenAI-compatible requests.
// Numbers keep both double and raw text so integer fields can be
// read without float surprises.
struct Json
{
    enum class Type
    {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object
    };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::map<std::string, Json> fields;

    const Json* find(const std::string& key) const
    {
        if (type != Type::Object)
        {
            return nullptr;
        }
        auto it = fields.find(key);
        if (it == fields.end())
        {
            return nullptr;
        }
        return &it->second;
    }
};

class JsonParser
{
public:
    explicit JsonParser(const std::string& text)
        : text_(text)
    {
    }

    Json parse()
    {
        Json value = parseValue();
        skipSpace();
        if (pos_ != text_.size())
        {
            throw std::runtime_error("trailing data after JSON value");
        }
        return value;
    }

private:
    void skipSpace()
    {
        while (pos_ < text_.size() &&
               (text_[pos_] == ' ' || text_[pos_] == '\t' ||
                text_[pos_] == '\r' || text_[pos_] == '\n'))
        {
            pos_++;
        }
    }

    char peek()
    {
        skipSpace();
        if (pos_ >= text_.size())
        {
            throw std::runtime_error("unexpected end of JSON");
        }
        return text_[pos_];
    }

    bool consume(char expected)
    {
        if (peek() == expected)
        {
            pos_++;
            return true;
        }
        return false;
    }

    void expect(char expected)
    {
        if (!consume(expected))
        {
            throw std::runtime_error(std::string("expected '") + expected +
                                     "' in JSON");
        }
    }

    void expectLiteral(const char* literal)
    {
        size_t length = std::string(literal).size();
        if (text_.compare(pos_, length, literal) != 0)
        {
            throw std::runtime_error("bad JSON literal");
        }
        pos_ += length;
    }

    static void appendUtf8(std::string& out, std::uint32_t cp)
    {
        if (cp < 0x80)
        {
            out.push_back(static_cast<char>(cp));
        }
        else if (cp < 0x800)
        {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else if (cp < 0x10000)
        {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else
        {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    std::uint32_t parseHex4()
    {
        if (pos_ + 4 > text_.size())
        {
            throw std::runtime_error("bad \\u escape in JSON string");
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; i++)
        {
            char c = text_[pos_++];
            value <<= 4;
            if (c >= '0' && c <= '9')
            {
                value |= static_cast<std::uint32_t>(c - '0');
            }
            else if (c >= 'a' && c <= 'f')
            {
                value |= static_cast<std::uint32_t>(c - 'a' + 10);
            }
            else if (c >= 'A' && c <= 'F')
            {
                value |= static_cast<std::uint32_t>(c - 'A' + 10);
            }
            else
            {
                throw std::runtime_error("bad \\u escape in JSON string");
            }
        }
        return value;
    }

    std::string parseString()
    {
        expect('"');
        std::string out;
        while (true)
        {
            if (pos_ >= text_.size())
            {
                throw std::runtime_error("unterminated JSON string");
            }
            char c = text_[pos_++];
            if (c == '"')
            {
                break;
            }
            if (c != '\\')
            {
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size())
            {
                throw std::runtime_error("unterminated JSON escape");
            }
            char esc = text_[pos_++];
            if (esc == '"' || esc == '\\' || esc == '/')
            {
                out.push_back(esc);
            }
            else if (esc == 'b')
            {
                out.push_back('\b');
            }
            else if (esc == 'f')
            {
                out.push_back('\f');
            }
            else if (esc == 'n')
            {
                out.push_back('\n');
            }
            else if (esc == 'r')
            {
                out.push_back('\r');
            }
            else if (esc == 't')
            {
                out.push_back('\t');
            }
            else if (esc == 'u')
            {
                std::uint32_t cp = parseHex4();
                if (cp >= 0xD800 && cp <= 0xDBFF &&
                    pos_ + 1 < text_.size() && text_[pos_] == '\\' &&
                    text_[pos_ + 1] == 'u')
                {
                    pos_ += 2;
                    std::uint32_t low = parseHex4();
                    if (low >= 0xDC00 && low <= 0xDFFF)
                    {
                        cp = 0x10000 + ((cp - 0xD800) << 10) +
                             (low - 0xDC00);
                    }
                    else
                    {
                        throw std::runtime_error(
                            "bad surrogate pair in JSON string");
                    }
                }
                appendUtf8(out, cp);
            }
            else
            {
                throw std::runtime_error("bad escape in JSON string");
            }
        }
        return out;
    }

    Json parseValue()
    {
        char c = peek();
        Json value;
        if (c == '{')
        {
            pos_++;
            value.type = Json::Type::Object;
            if (consume('}'))
            {
                return value;
            }
            while (true)
            {
                std::string key = parseString();
                expect(':');
                value.fields[key] = parseValue();
                if (consume('}'))
                {
                    break;
                }
                expect(',');
            }
            return value;
        }
        else if (c == '[')
        {
            pos_++;
            value.type = Json::Type::Array;
            if (consume(']'))
            {
                return value;
            }
            while (true)
            {
                value.items.push_back(parseValue());
                if (consume(']'))
                {
                    break;
                }
                expect(',');
            }
            return value;
        }
        else if (c == '"')
        {
            value.type = Json::Type::String;
            value.text = parseString();
            return value;
        }
        else if (c == 't')
        {
            expectLiteral("true");
            value.type = Json::Type::Bool;
            value.boolean = true;
            return value;
        }
        else if (c == 'f')
        {
            expectLiteral("false");
            value.type = Json::Type::Bool;
            value.boolean = false;
            return value;
        }
        else if (c == 'n')
        {
            expectLiteral("null");
            value.type = Json::Type::Null;
            return value;
        }
        else
        {
            size_t start = pos_;
            while (pos_ < text_.size() &&
                   std::string("-+0123456789.eE").find(text_[pos_]) !=
                       std::string::npos)
            {
                pos_++;
            }
            if (start == pos_)
            {
                throw std::runtime_error("bad JSON value");
            }
            value.type = Json::Type::Number;
            value.text = text_.substr(start, pos_ - start);
            value.number = std::stod(value.text);
            return value;
        }
    }

    const std::string& text_;
    size_t pos_ = 0;
};

std::string jsonEscape(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (unsigned char c : text)
    {
        if (c == '"')
        {
            out += "\\\"";
        }
        else if (c == '\\')
        {
            out += "\\\\";
        }
        else if (c == '\n')
        {
            out += "\\n";
        }
        else if (c == '\r')
        {
            out += "\\r";
        }
        else if (c == '\t')
        {
            out += "\\t";
        }
        else if (c < 0x20)
        {
            const char* hex = "0123456789abcdef";
            out += "\\u00";
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
        else
        {
            out.push_back(static_cast<char>(c));
        }
    }
    out.push_back('"');
    return out;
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
    JsonParser parser(json);
    Json root = parser.parse();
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
