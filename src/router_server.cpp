#include "router/router_server.hpp"
#include "router/compactor.hpp"
#include "router/json.hpp"
#include "router/openai.hpp"
#include <algorithm>
#include <cctype>
#include <exception>
#include <iostream>
#include <new>
#include <thread>

namespace router
{
namespace
{

std::string queryValue(const std::string& query,
                       const std::string& name)
{
    std::string prefix = name + "=";
    size_t pos = 0;
    while (pos < query.size())
    {
        size_t end = query.find('&', pos);
        if (end == std::string::npos)
        {
            end = query.size();
        }
        std::string pair = query.substr(pos, end - pos);
        if (pair.rfind(prefix, 0) == 0)
        {
            std::string value = pair.substr(prefix.size());
            std::string decoded;
            for (size_t i = 0; i < value.size(); i++)
            {
                if (value[i] == '%' && i + 2 < value.size())
                {
                    try
                    {
                        decoded.push_back(static_cast<char>(
                            std::stoi(value.substr(i + 1, 2),
                                      nullptr, 16)));
                        i += 2;
                        continue;
                    }
                    catch (const std::exception&)
                    {
                    }
                }
                decoded.push_back(value[i] == '+' ? ' '
                                                  : value[i]);
            }
            return decoded;
        }
        pos = end + 1;
    }
    return "";
}

// Explicit arc:N references in the last user message.
std::vector<uint64_t> arcReferences(const std::string& text)
{
    std::vector<uint64_t> ids;
    size_t pos = 0;
    while ((pos = text.find("arc:", pos)) != std::string::npos)
    {
        size_t begin = pos + 4;
        size_t end = begin;
        while (end < text.size() &&
               std::isdigit(static_cast<unsigned char>(text[end])))
        {
            end++;
        }
        if (end > begin)
        {
            try
            {
                ids.push_back(
                    static_cast<uint64_t>(std::stoull(
                        text.substr(begin, end - begin))));
            }
            catch (const std::exception&)
            {
            }
        }
        pos = end > pos ? end : pos + 4;
    }
    return ids;
}

} // namespace

Forwarder::~Forwarder()
{
}

bool HttpForwarder::forward(
    const ModelSpec& spec, const std::string& body,
    const std::function<bool(int, const std::string&)>& on_head,
    const std::function<bool(const std::string&)>& on_chunk,
    HttpClientResult& result)
{
    return httpClientRequest("127.0.0.1", spec.port, "POST",
                             "/v1/chat/completions", body,
                             "application/json", 0, on_head,
                             on_chunk, result);
}

RouterCore::RouterCore(Config config, BackendProcess& backend,
                       Forwarder& forwarder,
                       std::string expected_key)
    : config_(std::move(config)),
      backend_(backend),
      forwarder_(forwarder),
      expected_key_(std::move(expected_key)),
      switcher_(config_.models, config_.device)
{
}

RouterCore::~RouterCore()
{
}

RouterResponse RouterCore::errorResponse(
    int status, const std::string& message,
    const std::string& code, int retry_after_sec) const
{
    OpenAiCodec codec;
    RouterResponse response;
    response.status = status;
    response.body = codec.errorJson(
        message,
        status == 401 ? "authentication_error"
                      : "invalid_request_error",
        code);
    response.retry_after_sec = retry_after_sec;
    return response;
}

bool RouterCore::authorized(const HttpRequest& request) const
{
    if (!config_.auth.enabled)
    {
        return true;
    }
    std::string presented = request.header("x-api-key");
    if (presented.empty())
    {
        std::string auth = request.header("authorization");
        const std::string prefix = "Bearer ";
        if (auth.rfind(prefix, 0) == 0)
        {
            presented = auth.substr(prefix.size());
        }
    }
    return authorize(config_, presented, expected_key_);
}

const ModelSpec* RouterCore::findModel(const std::string& id) const
{
    for (const ModelSpec& model : config_.models)
    {
        if (model.id == id)
        {
            return &model;
        }
    }
    return nullptr;
}

RouterResponse RouterCore::handle(
    const HttpRequest& request,
    const std::function<bool(int, const std::string&)>& on_head,
    const std::function<bool(const std::string&)>& on_chunk)
{
    try
    {
        return handleInternal(request, on_head, on_chunk);
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception& e)
    {
        return errorResponse(500, e.what(), "internal_error");
    }
}

RouterResponse RouterCore::handleInternal(
    const HttpRequest& request,
    const std::function<bool(int, const std::string&)>& on_head,
    const std::function<bool(const std::string&)>& on_chunk)
{
    JsonCodec codec;
    if (request.method == "GET" && request.path == "/health")
    {
        Json root = Json::makeObject();
        root.fields["status"] = Json::makeString("ok");
        Json loaded = Json::makeArray();
        {
            // Never block health behind a long backend startup.
            std::unique_lock<std::mutex> lock(switch_mutex_,
                                              std::try_to_lock);
            if (!lock.owns_lock())
            {
                root.fields["switching"] = Json::makeBool(true);
                root.fields["loaded"] = loaded;
                root.fields["arc_entries"] =
                    Json::makeNumber(std::to_string(arc_.size()));
                RouterResponse response;
                response.body = codec.serialize(root);
                return response;
            }
            for (const auto& entry : loaded_)
            {
                if (entry.second)
                {
                    loaded.items.push_back(
                        Json::makeString(entry.first));
                }
            }
            root.fields["priority"] =
                Json::makeString(switcher_.priority());
            root.fields["pending"] =
                switcher_.pending()
                    ? Json::makeString(*switcher_.pending())
                    : Json();
        }
        root.fields["loaded"] = loaded;
        root.fields["arc_entries"] =
            Json::makeNumber(std::to_string(arc_.size()));
        RouterResponse response;
        response.body = codec.serialize(root);
        return response;
    }

    if (!authorized(request))
    {
        return errorResponse(401, "missing or wrong API key",
                             "unauthorized");
    }

    if (request.method == "GET" && request.path == "/v1/models")
    {
        Json root = Json::makeObject();
        root.fields["object"] = Json::makeString("list");
        Json data = Json::makeArray();
        for (const ModelSpec& model : config_.models)
        {
            Json item = Json::makeObject();
            item.fields["id"] = Json::makeString(model.id);
            item.fields["object"] = Json::makeString("model");
            item.fields["owned_by"] =
                Json::makeString("model-router");
            data.items.push_back(item);
        }
        root.fields["data"] = data;
        RouterResponse response;
        response.body = codec.serialize(root);
        return response;
    }

    if (request.method == "POST" &&
        request.path == "/v1/chat/completions")
    {
        return handleChat(request, on_head, on_chunk);
    }

    if (request.method == "GET" && request.path == "/arc/stats")
    {
        RouterResponse response;
        response.body = "{\"entries\":" +
                        std::to_string(arc_.size()) + "}";
        return response;
    }

    if (request.method == "GET" && request.path == "/arc/search")
    {
        std::string query = queryValue(request.query, "q");
        Json root = Json::makeObject();
        Json ids = Json::makeArray();
        for (uint64_t id : arc_.search(query, 10))
        {
            ids.items.push_back(
                Json::makeNumber(std::to_string(id)));
        }
        root.fields["ids"] = ids;
        RouterResponse response;
        response.body = codec.serialize(root);
        return response;
    }

    if (request.method == "GET" &&
        request.path.rfind("/arc/recall/", 0) == 0)
    {
        std::string id_text = request.path.substr(12);
        uint64_t id = 0;
        try
        {
            id = static_cast<uint64_t>(std::stoull(id_text));
        }
        catch (const std::exception&)
        {
            return errorResponse(400, "bad arc id", "bad_arc_id");
        }
        auto entry = arc_.get(id);
        if (!entry)
        {
            return errorResponse(404, "no such arc entry",
                                 "arc_not_found");
        }
        const size_t cap = 60000;
        std::string body = entry->body;
        bool truncated = body.size() > cap;
        if (truncated)
        {
            body.resize(cap);
        }
        Json root = Json::makeObject();
        root.fields["id"] =
            Json::makeNumber(std::to_string(entry->id));
        root.fields["title"] = Json::makeString(entry->title);
        root.fields["body"] = Json::makeString(body);
        root.fields["truncated"] = Json::makeBool(truncated);
        RouterResponse response;
        response.body = codec.serialize(root);
        return response;
    }

    return errorResponse(
        404, "not found: " + request.method + " " + request.path,
        "not_found");
}

std::string RouterCore::ensureLoaded(const ModelSpec& spec,
                                     int& status)
{
    // Caller holds switch_mutex_.
    SwitchResult result = switcher_.request(spec.id);
    if (result.decision == Decision::UnknownModel)
    {
        status = 404;
        return result.reason;
    }
    if (result.decision == Decision::Busy503)
    {
        status = 503;
        std::cerr << "[router] busy: " << result.reason
                  << " (pending=" << spec.id << ")\n";
        return result.reason;
    }
    if (result.decision == Decision::Budget503)
    {
        status = 503;
        return result.reason;
    }
    if (result.decision == Decision::Forward)
    {
        status = 200;
        return "";
    }

    // StartAndForward: evict idle non-coexist models first.
    // For same-port exclusive pairs this stop waits for the
    // port to be released before the next start binds it.
    for (const std::string& evict_id : result.evict)
    {
        const ModelSpec* evict_spec = findModel(evict_id);
        if (evict_spec == nullptr)
        {
            continue;
        }
        std::string error;
        if (!backend_.stop(*evict_spec, error))
        {
            status = 503;
            return "failed to stop " + evict_id + ": " + error;
        }
        switcher_.markUnloaded(evict_id);
        loaded_[evict_id] = false;
    }

    std::string error;
    if (!backend_.start(spec, error))
    {
        status = 503;
        return "failed to start " + spec.id + ": " + error;
    }
    if (!backend_.warmup(spec, error))
    {
        std::string stop_error;
        backend_.stop(spec, stop_error);
        status = 503;
        return error;
    }
    switcher_.markLoaded(spec.id);
    loaded_[spec.id] = true;
    status = 200;
    return "";
}

void RouterCore::maybeSwitchPending()
{
    if (stopping_.load())
    {
        return;
    }
    std::string pending_id;
    {
        std::lock_guard<std::mutex> lock(switch_mutex_);
        auto pending = switcher_.takePendingIfIdle();
        if (!pending)
        {
            return;
        }
        pending_id = *pending;
    }
    // Switch in the background so the finished generation's
    // response is not delayed by the next model loading.
    std::thread worker(
        [this, pending_id]()
        {
            const ModelSpec* spec = findModel(pending_id);
            if (spec == nullptr)
            {
                return;
            }
            std::lock_guard<std::mutex> lock(switch_mutex_);
            int status = 200;
            std::string error = ensureLoaded(*spec, status);
            if (!error.empty())
            {
                std::cerr << "[router] pending switch to "
                          << pending_id << " failed: " << error
                          << "\n";
            }
        });
    worker.detach();
}

RouterResponse RouterCore::handleChat(
    const HttpRequest& request,
    const std::function<bool(int, const std::string&)>& on_head,
    const std::function<bool(const std::string&)>& on_chunk)
{
    JsonCodec codec;
    Json root;
    std::string parse_error;
    if (!codec.parse(request.body, root, parse_error) ||
        root.type != Json::Type::Object)
    {
        return errorResponse(400,
                             "bad JSON: " + parse_error,
                             "bad_json");
    }
    OpenAiCodec openai;
    ChatRequest chat;
    std::string chat_error;
    if (!openai.parseChatRequest(request.body, chat, chat_error))
    {
        return errorResponse(400, chat_error, "bad_request");
    }
    const ModelSpec* spec_ptr = findModel(chat.model);
    if (spec_ptr == nullptr)
    {
        return errorResponse(404, "unknown model: " + chat.model,
                             "model_not_found");
    }
    ModelSpec spec = *spec_ptr;

    // ARC/compaction common layer. Unknown fields (tools and
    // friends) are preserved: only the messages array is
    // rewritten, and only when compaction actually ran.
    const Json* messages_json = root.find("messages");
    std::vector<Message> messages;
    for (size_t i = 0; i < chat.messages.size(); i++)
    {
        Message message;
        message.role = chat.messages[i].role;
        message.content = chat.messages[i].content;
        message.has_image = chat.messages[i].has_image;
        if (messages_json != nullptr &&
            i < messages_json->items.size())
        {
            const Json* tool_calls =
                messages_json->items[i].find("tool_calls");
            if (tool_calls != nullptr)
            {
                message.tool_calls_json =
                    codec.serialize(*tool_calls);
            }
        }
        messages.push_back(message);
    }
    std::string tools_json;
    const Json* tools = root.find("tools");
    if (tools != nullptr)
    {
        tools_json = codec.serialize(*tools);
    }

    CompactOptions options;
    options.budget_tokens = spec.arc_budget > 0
                                ? spec.arc_budget
                                : 40960;
    // arc_budget is the compaction target, not the refusal
    // line. Fixed overhead (tools + system prompt) can exceed
    // it alone; refuse only past the physical ctx, keeping a
    // small generation allowance, and clamp max_tokens below.
    options.hard_limit_tokens =
        spec.ctx > 1024 ? spec.ctx - 1024 : options.budget_tokens;
    options.threshold_tokens = spec.arc_threshold > 0
                                   ? spec.arc_threshold
                                   : 131072;
    options.vision = spec.vision;
    options.reject_images = true;
    CompactResult compacted =
        compact(arc_, messages, tools_json, options);
    if (!compacted.ok)
    {
        int status =
            compacted.error.find("image") != std::string::npos
                ? 400
                : 413;
        std::cerr << "[router] compaction refused for "
                  << spec.id << ": " << compacted.error
                  << " before=" << compacted.before_tokens
                  << " after=" << compacted.after_tokens << "\n";
        return errorResponse(status, compacted.error,
                             "compaction_refused");
    }
    if (!compacted.trigger.empty())
    {
        std::cerr << "[router] compaction " << compacted.trigger
                  << " model=" << spec.id
                  << " before=" << compacted.before_tokens
                  << " after=" << compacted.after_tokens
                  << " tools=" << compacted.tools_tokens
                  << " fixed=" << compacted.fixed_tokens
                  << " budget=" << compacted.budget_tokens
                  << " hard=" << compacted.hard_limit_tokens
                  << " stored=" << compacted.stored << "\n";
    }
    if (!compacted.system_messages.empty() &&
        messages_json != nullptr)
    {
        // Prefix (system/developer) and recent suffix keep their
        // original JSON objects; citations go between them.
        Json new_messages = Json::makeArray();
        size_t prefix = (std::min)(compacted.kept_prefix,
                                   messages_json->items.size());
        for (size_t i = 0; i < prefix; i++)
        {
            new_messages.items.push_back(messages_json->items[i]);
        }
        for (const std::string& system_text :
             compacted.system_messages)
        {
            Json item = Json::makeObject();
            item.fields["role"] = Json::makeString("system");
            item.fields["content"] =
                Json::makeString(system_text);
            new_messages.items.push_back(item);
        }
        size_t begin = messages_json->items.size() >
                               compacted.kept_recent
                           ? messages_json->items.size() -
                                 compacted.kept_recent
                           : prefix;
        if (begin < prefix)
        {
            begin = prefix;
        }
        for (size_t i = begin; i < messages_json->items.size();
             i++)
        {
            new_messages.items.push_back(messages_json->items[i]);
        }
        root.fields["messages"] = new_messages;
    }

    // Clamp generation to the room left in the physical ctx
    // instead of refusing a prompt that fits. On Intel Arc the
    // KV buffer is allocated at a fixed size for ctx and does
    // not grow or shrink per request, so prompt + generation
    // must stay inside that fixed buffer.
    if (spec.ctx > 0)
    {
        int room = spec.ctx - compacted.after_tokens;
        if (room < 1)
        {
            room = 1;
        }
        // Only clamp what would not fit. An unspecified
        // max_tokens is left alone while room is ample; when
        // the prompt leaves little room, cap generation at
        // that room so it cannot run past the fixed KV buffer.
        int allowance = chat.max_tokens;
        if (allowance > room)
        {
            allowance = room;
        }
        if (allowance <= 0 && room < 16384)
        {
            allowance = room;
        }
        if (allowance > 0 && chat.max_tokens != allowance)
        {
            if (root.find("max_completion_tokens") != nullptr)
            {
                root.fields["max_completion_tokens"] =
                    Json::makeNumber(std::to_string(allowance));
            }
            else
            {
                root.fields["max_tokens"] =
                    Json::makeNumber(std::to_string(allowance));
            }
            std::cerr << "[router] max_tokens clamped model="
                      << spec.id << " requested="
                      << chat.max_tokens
                      << " allowance=" << allowance
                      << " room=" << room
                      << " ctx=" << spec.ctx << "\n";
        }
    }

    // Explicit arc:N recall from the last user message.
    std::string last_user;
    for (const ChatMessage& message : chat.messages)
    {
        if (message.role == "user")
        {
            last_user = message.content;
        }
    }
    std::vector<uint64_t> references = arcReferences(last_user);
    if (!references.empty())
    {
        std::string recall_text;
        for (uint64_t id : references)
        {
            auto entry = arc_.get(id);
            if (!entry)
            {
                continue;
            }
            std::string excerpt = entry->body.substr(0, 6000);
            recall_text += "[ARC recall arc:" +
                           std::to_string(id) + " " +
                           entry->title + "]\n" + excerpt +
                           "\n";
        }
        if (!recall_text.empty() &&
            estimateTokens(recall_text) +
                    compacted.after_tokens <=
                compacted.hard_limit_tokens)
        {
            Json* messages_field = root.find("messages");
            if (messages_field != nullptr &&
                messages_field->type == Json::Type::Array)
            {
                Json item = Json::makeObject();
                item.fields["role"] =
                    Json::makeString("system");
                item.fields["content"] =
                    Json::makeString(recall_text);
                messages_field->items.insert(
                    messages_field->items.begin(), item);
                std::cerr << "[router] arc recall injected "
                             "entries="
                          << references.size() << "\n";
            }
        }
    }

    std::string forward_body = codec.serialize(root);

    {
        std::lock_guard<std::mutex> lock(switch_mutex_);
        int status = 200;
        std::string error = ensureLoaded(spec, status);
        if (!error.empty())
        {
            return errorResponse(status, error,
                                 status == 503 ? "busy"
                                               : "switch_failed",
                                 status == 503 ? 5 : 0);
        }
        switcher_.generationStarted(spec.id);
    }

    HttpClientResult result;
    bool transport_ok = forwarder_.forward(
        spec, forward_body,
        chat.stream ? on_head
                    : std::function<bool(
                          int, const std::string&)>(),
        chat.stream ? on_chunk
                    : std::function<bool(const std::string&)>(),
        result);

    {
        std::lock_guard<std::mutex> lock(switch_mutex_);
        switcher_.generationFinished(spec.id);
        if (!transport_ok)
        {
            // Backend died or never answered: next request
            // restarts it instead of forwarding into the void.
            switcher_.markUnloaded(spec.id);
            loaded_[spec.id] = false;
        }
    }
    maybeSwitchPending();

    if (!transport_ok)
    {
        return errorResponse(502,
                             "backend " + spec.id + ": " +
                                 result.error,
                             "backend_unreachable");
    }
    RouterResponse response;
    response.status = result.status;
    response.content_type = result.content_type;
    response.body = result.body;
    response.streamed = result.streamed;
    return response;
}

void RouterCore::shutdown()
{
    stopping_.store(true);
    std::lock_guard<std::mutex> lock(switch_mutex_);
    for (const ModelSpec& model : config_.models)
    {
        if (loaded_[model.id])
        {
            std::string error;
            backend_.stop(model, error);
            switcher_.markUnloaded(model.id);
            loaded_[model.id] = false;
        }
    }
}

} // namespace router
