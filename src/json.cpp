#include "router/json.hpp"
#include <cstdint>
#include <exception>
#include <new>
#include <stdexcept>

namespace router
{
namespace
{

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

std::string escapeText(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (char raw : text)
    {
        unsigned char c = static_cast<unsigned char>(raw);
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

} // namespace

Json::Json()
{
}

Json Json::makeBool(bool value)
{
    Json json;
    json.type = Type::Bool;
    json.boolean = value;
    return json;
}

Json Json::makeNumber(const std::string& raw)
{
    Json json;
    json.type = Type::Number;
    json.text = raw;
    json.number = std::stod(raw);
    return json;
}

Json Json::makeString(const std::string& value)
{
    Json json;
    json.type = Type::String;
    json.text = value;
    return json;
}

Json Json::makeArray()
{
    Json json;
    json.type = Type::Array;
    return json;
}

Json Json::makeObject()
{
    Json json;
    json.type = Type::Object;
    return json;
}

const Json* Json::find(const std::string& key) const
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

Json* Json::find(const std::string& key)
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

std::string Json::stringField(const std::string& key) const
{
    const Json* value = find(key);
    if (value == nullptr || value->type != Type::String)
    {
        return "";
    }
    return value->text;
}

bool JsonCodec::parse(const std::string& text, Json& value,
                      std::string& error) const
{
    try
    {
        value = parseInternal(text);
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

Json JsonCodec::parseInternal(const std::string& text) const
{
    JsonParser parser(text);
    return parser.parse();
}

std::string JsonCodec::escape(const std::string& text) const
{
    return escapeText(text);
}

std::string JsonCodec::serialize(const Json& value) const
{
    std::string out;
    serializeInternal(value, out);
    return out;
}

void JsonCodec::serializeInternal(const Json& value,
                                  std::string& out) const
{
    if (value.type == Json::Type::Null)
    {
        out += "null";
    }
    else if (value.type == Json::Type::Bool)
    {
        out += value.boolean ? "true" : "false";
    }
    else if (value.type == Json::Type::Number)
    {
        out += value.text.empty() ? "0" : value.text;
    }
    else if (value.type == Json::Type::String)
    {
        out += escapeText(value.text);
    }
    else if (value.type == Json::Type::Array)
    {
        out.push_back('[');
        bool first = true;
        for (const Json& item : value.items)
        {
            if (!first)
            {
                out.push_back(',');
            }
            first = false;
            serializeInternal(item, out);
        }
        out.push_back(']');
    }
    else
    {
        out.push_back('{');
        bool first = true;
        for (const auto& field : value.fields)
        {
            if (!first)
            {
                out.push_back(',');
            }
            first = false;
            out += escapeText(field.first);
            out.push_back(':');
            serializeInternal(field.second, out);
        }
        out.push_back('}');
    }
}

} // namespace router
