#pragma once
#include <map>
#include <string>
#include <vector>

namespace router
{

// Minimal JSON value, enough for OpenAI-compatible requests.
// Numbers keep both double and raw text so integer fields can be
// read without float surprises, and unknown fields survive a
// parse/serialize round trip (tools, tool_calls, and friends must
// reach the backend unchanged).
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

    Json();
    static Json makeBool(bool value);
    static Json makeNumber(const std::string& raw);
    static Json makeString(const std::string& value);
    static Json makeArray();
    static Json makeObject();

    const Json* find(const std::string& key) const;
    Json* find(const std::string& key);
    std::string stringField(const std::string& key) const;

    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::map<std::string, Json> fields;
};

// Parsing exceptions are contained inside this class; callers
// receive a bool and an error string. Allocation failure is not
// converted to a parse error; it is allowed to terminate.
class JsonCodec
{
public:
    bool parse(const std::string& text, Json& value,
               std::string& error) const;
    std::string serialize(const Json& value) const;
    std::string escape(const std::string& text) const;

private:
    Json parseInternal(const std::string& text) const;
    void serializeInternal(const Json& value, std::string& out) const;
};

} // namespace router
