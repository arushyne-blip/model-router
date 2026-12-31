#include "router/arc.hpp"
#include "router/compactor.hpp"
#include "router/config.hpp"
#include "router/openai.hpp"
#include "router/json.hpp"
#include "router/openvino_backend.hpp"
#include "router/router_server.hpp"
#include "router/switcher.hpp"
#include <iostream>
#include <string>
#include <memory>
#include <set>
#include <thread>
#include <chrono>
#include <vector>

using namespace router;
static int passed = 0;
static int total = 0;

#define CHECK(cond)                                                        \
    do                                                                     \
    {                                                                      \
        total++;                                                           \
        if (cond)                                                          \
        {                                                                  \
            passed++;                                                      \
        }                                                                  \
        else                                                               \
        {                                                                  \
            std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n";      \
        }                                                                  \
    } while (0)

static ModelSpec spec(const std::string& id, Backend b, double vram,
                      double ram)
{
    ModelSpec m;
    m.id = id;
    m.backend = b;
    m.peak_vram_gb = vram;
    m.peak_ram_gb = ram;
    return m;
}


// Fake engine: verifies the OpenAI-compatible surface without
// OpenVINO GenAI or any model file.
class FakeEngine : public TextEngine
{
public:
    bool load(const std::string& model_dir, const std::string& device,
              std::string& error) override
    {
        if (model_dir.empty() || device.empty())
        {
            error = "model_dir and device are required";
            return false;
        }
        loaded_ = true;
        error.clear();
        return true;
    }

    bool loaded() const override
    {
        return loaded_;
    }

    GenerationResult generate(
        const std::vector<ChatMessage>& messages,
        const GenerationParams& params,
        const std::function<bool(const std::string&)>& on_token) override
    {
        GenerationResult result;
        if (!loaded_)
        {
            result.error = "model is not loaded";
            return result;
        }
        if (fail)
        {
            result.error = "fake generation failure";
            return result;
        }
        result.text = "echo:" + messages.back().content;
        if (empty)
        {
            result.text = "";
        }
        if (params.max_new_tokens > 0 &&
            static_cast<int>(result.text.size()) > params.max_new_tokens)
        {
            result.text.resize(
                static_cast<size_t>(params.max_new_tokens));
            result.finish_reason = "length";
        }
        if (on_token && !silent_stream)
        {
            on_token(result.text);
        }
        result.ok = true;
        return result;
    }

    // Failure shapes seen on the B580 machine (2026-12-31):
    // generation "succeeds" with no text, or returns text
    // without ever calling the streamer.
    bool empty = false;
    bool silent_stream = false;
    bool fail = false;

private:
    bool loaded_ = false;
};

// Fake backend process + forwarder for router core tests.
// Records start/stop order so same-port exclusive switching
// (stop E4B, then start 12B on the same port) is verified.
class FakeBackend : public BackendProcess
{
public:
    bool start(const ModelSpec& spec, std::string& error) override
    {
        events.push_back("start:" + spec.id);
        if (fail_start)
        {
            error = "fake start failure";
            return false;
        }
        running.insert(spec.id);
        error.clear();
        return true;
    }
    bool stop(const ModelSpec& spec, std::string& error) override
    {
        events.push_back("stop:" + spec.id);
        running.erase(spec.id);
        error.clear();
        return true;
    }
    bool healthy(const ModelSpec& spec) override
    {
        return running.count(spec.id) != 0;
    }
    bool warmup(const ModelSpec&, std::string& error) override
    {
        error.clear();
        return true;
    }
    std::vector<std::string> events;
    std::set<std::string> running;
    bool fail_start = false;
};

class FakeForwarder : public Forwarder
{
public:
    bool forward(
        const ModelSpec& spec, const std::string& body,
        const std::function<bool(int, const std::string&)>& on_head,
        const std::function<bool(const std::string&)>& on_chunk,
        HttpClientResult& result) override
    {
        last_model = spec.id;
        last_body = body;
        last_forward_path = spec.forward_path;
        if (delay_ms > 0)
        {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(delay_ms));
        }
        result.ok = true;
        result.status = 200;
        result.content_type = "application/json";
        if (error_status)
        {
            // Backend answered 503 (e.g. generation failed)
            // to a streaming request. The router must not
            // forward that as an SSE stream head; the error
            // body has to reach the client as a plain error.
            result.status = 503;
            if (on_head && on_chunk &&
                body.find("\"stream\":true") !=
                    std::string::npos)
            {
                result.streamed =
                    on_head(503, "application/json");
                if (result.streamed)
                {
                    on_chunk("{\"error\":{\"message\":"
                             "\"generation failed\"}}");
                    return true;
                }
            }
            result.body = "{\"error\":{\"message\":"
                          "\"generation failed\"}}";
            return true;
        }
        if (on_head && on_chunk &&
            body.find("\"stream\":true") != std::string::npos)
        {
            result.streamed = on_head(200, "text/event-stream");
            if (result.streamed)
            {
                if (!done_empty)
                {
                    on_chunk(
                        "data: {\"choices\":[{\"delta\":"
                        "{\"content\":\"echo:" +
                        spec.id + "\"}}]}\n\n");
                }
                if (die_mid_stream)
                {
                    // Backend process died during generation
                    // (GPU memory freed, no more output). The
                    // stream head already reached the client.
                    result.ok = false;
                    result.error = "no response from backend";
                    return false;
                }
                if (no_done)
                {
                    // Close-delimited stream that simply ends:
                    // transport looks fine, but no [DONE]
                    // ever arrived (backend died; the socket
                    // close is indistinguishable from a
                    // normal end without the terminator).
                    return true;
                }
                on_chunk("data: [DONE]\n\n");
                return true;
            }
        }
        if (empty_body)
        {
            result.body = "";
            return true;
        }
        result.body = "{\"model\":\"" + spec.id +
                      "\",\"choices\":[{\"message\":{"
                      "\"role\":\"assistant\","
                      "\"content\":\"ok\"}}]}";
        return true;
    }
    std::string last_model;
    std::string last_body;
    std::string last_forward_path;
    int delay_ms = 0;
    bool error_status = false;
    bool die_mid_stream = false;
    bool no_done = false;
    bool done_empty = false;
    bool empty_body = false;
};

static HttpRequest chatRequest(const std::string& model,
                               const std::string& content)
{
    HttpRequest request;
    request.method = "POST";
    request.path = "/v1/chat/completions";
    request.body = "{\"model\":\"" + model +
                   "\",\"messages\":[{\"role\":\"user\","
                   "\"content\":\"" +
                   content + "\"}]}";
    return request;
}

static Config twoModelConfig()
{
    Config cfg;
    cfg.device.vram_gb = 12;
    cfg.device.ram_gb = 48;
    ModelSpec e4b = spec("gemma-4-e4b-ov", Backend::Ovms, 5, 2);
    e4b.port = 8084; // same port: exclusive, no coexist entry
    e4b.command = "ovms.exe --model_name gemma-4-e4b-ov";
    e4b.forward_path = "/v3/chat/completions";
    e4b.models_path = "/v3/models";
    e4b.health_path = "/v3/models";
    ModelSpec b12 = spec("gemma-4-12b-ov", Backend::Ovms, 9, 2);
    b12.port = 8084;
    b12.command = "ovms.exe --model_name gemma-4-12b-ov";
    b12.forward_path = "/v3/chat/completions";
    b12.models_path = "/v3/models";
    b12.health_path = "/v3/models";
    cfg.models = {e4b, b12};
    return cfg;
}


int main()
{
    // SHA-256 known vector
    CHECK(sha256Hex("abc") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    // Switcher: last caller wins, generation never interrupted
    {
        DeviceBudget d;
        d.vram_gb = 12;
        d.ram_gb = 48;
        Switcher sw({spec("qwen-maya", Backend::Maya, 11, 30),
                     spec("gemma", Backend::LlamaCpp, 9, 2)},
                    d);
        auto r1 = sw.request("qwen-maya");
        CHECK(r1.decision == Decision::StartAndForward);
        sw.markLoaded("qwen-maya");
        CHECK(sw.request("qwen-maya").decision == Decision::Forward);
        sw.generationStarted("qwen-maya");
        auto r2 = sw.request("gemma");
        CHECK(r2.decision == Decision::Busy503);
        CHECK(sw.pending().has_value());
        // Last caller wins: a fresh request for the loaded
        // model cancels the stale pending switch. Otherwise
        // the pending switch evicts the model the client just
        // asked for again, and client retries ping-pong
        // start/stop between the two exclusive models.
        CHECK(sw.request("qwen-maya").decision ==
              Decision::Forward);
        CHECK(!sw.pending().has_value());
        sw.generationFinished("qwen-maya");
        CHECK(!sw.pending().has_value());
        auto r3 = sw.request("gemma");
        CHECK(r3.decision == Decision::StartAndForward);
        CHECK(r3.evict.size() == 1 && r3.evict[0] == "qwen-maya");
        CHECK(sw.request("nope").decision == Decision::UnknownModel);
    }

    // Switcher: budget refusal instead of OOM
    {
        DeviceBudget d;
        d.vram_gb = 12;
        d.ram_gb = 48;
        Switcher sw({spec("huge", Backend::LlamaCpp, 20, 2)}, d);
        CHECK(sw.request("huge").decision == Decision::Budget503);
    }

    // ARC: occurrence IDs, source_key, secret, search, grep, range
    {
        MemoryArcStore store;
        auto a = store.put("t", "hello needle world", "call-1");
        auto retry = store.put("t", "hello needle world", "call-1");
        auto other = store.put("t", "hello needle world", "call-2");
        CHECK(a.ok && retry.ok && retry.id == a.id);
        CHECK(other.ok && other.id != a.id); // not deduped
        auto clash = store.put("t", "different", "call-1");
        CHECK(!clash.ok && clash.error == "source_key_collision");
        auto sec = store.put("t", "api_key=xyz");
        CHECK(!sec.ok && sec.error == "secret_rejected");
        CHECK(store.search("needle").size() == 2);
        CHECK(store.search("absent").empty());
        auto e = store.get(a.id);
        CHECK(e.has_value());
        CHECK(citation(*e).size() < 200);
        auto g = grepLines(*e, "needle");
        CHECK(g.size() == 1 && g[0].first == 1);
        auto range = recallRange(*e, 6, 12);
        CHECK(range && *range == "needle");
        CHECK(!recallRange(*e, 0, 9999).has_value());
    }

    // Compactor: many small messages bundled into budget
    {
        MemoryArcStore store;
        std::vector<Message> msgs;
        for (int i = 0; i < 800; i++)
        {
            msgs.push_back({"user",
                            std::string(200, 'x') + std::to_string(i),
                            "",
                            false});
        }
        std::string tools(20000, 't');
        CompactOptions opt;
        opt.budget_tokens = 40960;
        auto r = compact(store, msgs, tools, opt);
        CHECK(r.before_tokens > opt.budget_tokens);
        CHECK(r.ok);
        CHECK(r.after_tokens <= opt.budget_tokens);
        CHECK(r.stored > 0);
    }

    // Compactor: over-128K trigger, image omission, final guard
    {
        MemoryArcStore store;
        std::vector<Message> msgs;
        msgs.push_back({"user", std::string(400000, 'y'), "", false});
        for (int i = 0; i < 6; i++)
        {
            msgs.push_back({"user", "hi", "", false});
        }
        CompactOptions opt;
        auto r = compact(store, msgs, "", opt);
        CHECK(r.trigger == "over_128k");
        CHECK(r.ok && r.after_tokens <= opt.budget_tokens);

        std::vector<Message> img = {{"user", "look", "", true}};
        auto r2 = compact(store, img, "", opt);
        CHECK(!r2.ok); // vision off + reject
        opt.reject_images = false;
        auto r3 = compact(store, img, "", opt);
        CHECK(r3.ok && !r3.messages[0].has_image);
    }

    // Config: parser contains exceptions and returns an error string
    {
        ConfigParser parser;
        Config cfg;
        std::string error;
        bool ok = parser.parse(
            "[device]\nvram_gb=12\nram_gb=48\n"
            "[model:qwen-maya]\nbackend=maya\nport=8080\nvision=false\n"
            "peak_vram_gb=11\npeak_ram_gb=30\n"
            "[model:gemma]\nbackend=llama\nport=8083\nvision=false\n",
            cfg, error);
        CHECK(ok);
        CHECK(error.empty());
        CHECK(cfg.models.size() == 2);
        CHECK(cfg.models[0].backend == Backend::Maya);
        CHECK(!cfg.models[0].vision);
        CHECK(cfg.device.vram_gb == 12);
        CHECK(!cfg.auth.enabled); // standard: disabled
        CHECK(authorize(cfg, "", ""));

        Config bad_cfg;
        std::string bad_error;
        bool bad_ok = parser.parse("[model:gemma]\nunknown=1\n", bad_cfg,
                                   bad_error);
        CHECK(!bad_ok);
        CHECK(!bad_error.empty());
    }

    // Auth: optional, disabled by default; key via env name only
    {
        ConfigParser parser;
        Config cfg;
        std::string error;
        bool ok = parser.parse(
            "[auth]\nenabled=true\napi_key_env=MY_ROUTER_KEY\n"
            "[model:gemma]\nbackend=llama\nport=8083\n",
            cfg, error);
        CHECK(ok);
        CHECK(cfg.auth.enabled);
        CHECK(cfg.auth.api_key_env == "MY_ROUTER_KEY");
        CHECK(authorize(cfg, "test-key", "test-key"));
        CHECK(!authorize(cfg, "wrong", "test-key"));
        CHECK(!authorize(cfg, "", "test-key"));
        CHECK(!authorize(cfg, "test-key", ""));
    }


    // OpenVINO backend: OpenAI-compatible surface with a fake engine
    {
        OpenVinoBackend backend(
            "gemma4-ov",
            std::unique_ptr<TextEngine>(new FakeEngine()));
        std::string response;
        CHECK(backend.handleHealth(response) == 503);
        CHECK(backend.handleChat(
                  "{\"model\":\"gemma4-ov\",\"messages\":"
                  "[{\"role\":\"user\",\"content\":\"hi\"}]}",
                  response) == 503);
        std::string error;
        CHECK(backend.load("<model-dir>", "GPU", error));
        CHECK(backend.handleHealth(response) == 200);
        CHECK(backend.handleModels(response) == 200);
        CHECK(response.find("gemma4-ov") != std::string::npos);
        CHECK(backend.handleChat(
                  "{\"model\":\"gemma4-ov\",\"messages\":"
                  "[{\"role\":\"system\",\"content\":\"s\"},"
                  "{\"role\":\"user\",\"content\":\"hello\"}]}",
                  response) == 200);
        CHECK(response.find("echo:hello") != std::string::npos);
        CHECK(response.find("chat.completion") != std::string::npos);
        // Wrong model, bad JSON, image while vision is omitted
        CHECK(backend.handleChat(
                  "{\"model\":\"other\",\"messages\":"
                  "[{\"role\":\"user\",\"content\":\"hi\"}]}",
                  response) == 404);
        CHECK(backend.handleChat("not json", response) == 400);
        CHECK(backend.handleChat(
                  "{\"model\":\"gemma4-ov\",\"messages\":"
                  "[{\"role\":\"user\",\"content\":"
                  "[{\"type\":\"text\",\"text\":\"look\"},"
                  "{\"type\":\"image_url\",\"image_url\":"
                  "{\"url\":\"x\"}}]}]}",
                  response) == 400);
        CHECK(response.find("vision_omitted") != std::string::npos);
        // Streaming chunks end with [DONE]
        std::string streamed;
        auto on_chunk = [&streamed](const std::string& chunk)
        {
            streamed += chunk;
            return true;
        };
        CHECK(backend.handleChatStream(
                  "{\"model\":\"gemma4-ov\",\"stream\":true,"
                  "\"messages\":[{\"role\":\"user\","
                  "\"content\":\"hi\"}]}",
                  on_chunk, response) == 200);
        CHECK(streamed.find("echo:hi") != std::string::npos);
        CHECK(streamed.find("[DONE]") != std::string::npos);
        // Stub engine (built without OpenVINO GenAI) refuses clearly.
        // Skipped when the real engine is compiled in.
#if !defined(MODEL_ROUTER_HAVE_OPENVINO)
        std::unique_ptr<TextEngine> stub = makeOpenVinoEngine();
        std::string stub_error;
        CHECK(!stub->load("<model-dir>", "GPU", stub_error));
        CHECK(stub_error.find("MODEL_ROUTER_OPENVINO") !=
              std::string::npos);
#endif
    }

    // Config: openvino backend keys
    {
        ConfigParser parser;
        Config cfg;
        std::string error;
        bool ok = parser.parse(
            "[model:gemma4-ov]\nbackend=openvino\nport=8084\n"
            "model_dir=<model-dir>\nov_device=GPU\nvision=false\n",
            cfg, error);
        CHECK(ok);
        CHECK(cfg.models.size() == 1);
        CHECK(cfg.models[0].backend == Backend::OpenVino);
        CHECK(cfg.models[0].ov_device == "GPU");
        CHECK(cfg.models[0].model_dir == "<model-dir>");
        CHECK(cfg.models[0].forward_path ==
              "/v1/chat/completions");
    }

    // Config: OVMS backend (external ovms.exe, /v3 API)
    {
        ConfigParser parser;
        Config cfg;
        std::string error;
        bool ok = parser.parse(
            "[model:gemma-4-12b-ov]\nbackend=ovms\nport=8084\n"
            "health_path=/v3/models\n"
            "forward_path=/v3/chat/completions\n"
            "models_path=/v3/models\n",
            cfg, error);
        CHECK(ok);
        CHECK(cfg.models[0].backend == Backend::Ovms);
        CHECK(cfg.models[0].forward_path ==
              "/v3/chat/completions");
        CHECK(cfg.models[0].models_path == "/v3/models");
        // A path without the leading slash is a config error,
        // not a silently broken forward.
        Config bad;
        CHECK(!parser.parse(
            "[model:x]\nbackend=ovms\nport=8084\n"
            "forward_path=v3/chat/completions\n",
            bad, error));
    }


    // Router core: same-port exclusive E4B -> 12B switching.
    // No port change is needed; stop must precede start.
    {
        FakeBackend backend;
        FakeForwarder forwarder;
        RouterCore core(twoModelConfig(), backend, forwarder, "");
        auto r1 = core.handle(chatRequest("gemma-4-e4b-ov", "hi"),
                              nullptr, nullptr);
        CHECK(r1.status == 200);
        CHECK(backend.events.size() == 1 &&
              backend.events[0] == "start:gemma-4-e4b-ov");
        auto r2 = core.handle(chatRequest("gemma-4-12b-ov", "hi"),
                              nullptr, nullptr);
        CHECK(r2.status == 200);
        CHECK(backend.events.size() == 3 &&
              backend.events[1] == "stop:gemma-4-e4b-ov" &&
              backend.events[2] == "start:gemma-4-12b-ov");
        CHECK(backend.running.size() == 1);
        // OVMS serves chat under /v3, not /v1
        CHECK(forwarder.last_forward_path ==
              "/v3/chat/completions");
        // Unknown model and health/models surface
        CHECK(core.handle(chatRequest("nope", "hi"), nullptr,
                          nullptr)
                  .status == 404);
        HttpRequest health;
        health.method = "GET";
        health.path = "/health";
        auto h = core.handle(health, nullptr, nullptr);
        CHECK(h.status == 200 &&
              h.body.find("gemma-4-12b-ov") !=
                  std::string::npos);
        HttpRequest models;
        models.method = "GET";
        models.path = "/v1/models";
        auto m = core.handle(models, nullptr, nullptr);
        CHECK(m.status == 200 &&
              m.body.find("gemma-4-e4b-ov") != std::string::npos &&
              m.body.find("gemma-4-12b-ov") != std::string::npos);
        // Streaming passes through
        std::string streamed;
        HttpRequest stream_req =
            chatRequest("gemma-4-12b-ov", "hi");
        stream_req.body =
            "{\"model\":\"gemma-4-12b-ov\",\"stream\":true,"
            "\"messages\":[{\"role\":\"user\","
            "\"content\":\"hi\"}]}";
        auto on_head = [](int, const std::string&)
        {
            return true;
        };
        auto on_chunk = [&streamed](const std::string& chunk)
        {
            streamed += chunk;
            return true;
        };
        auto rs = core.handle(stream_req, on_head, on_chunk);
        CHECK(rs.status == 200 && rs.streamed);
        CHECK(streamed.find("[DONE]") != std::string::npos);
    }

    // Router core: generation is never interrupted. A competing
    // same-port request gets 503 + pending. The switch must
    // NOT then run proactively after the generation finishes:
    // the pending request already returned 503, so evicting
    // the just-used model for it makes client retries of the
    // two exclusive models ping-pong start/stop (VS Code
    // "hello", 2026-12-31). The next actual request for the
    // pending model drives exactly one switch.
    {
        FakeBackend backend;
        FakeForwarder forwarder;
        forwarder.delay_ms = 400;
        RouterCore core(twoModelConfig(), backend, forwarder, "");
        RouterResponse first;
        std::thread worker(
            [&]()
            {
                first = core.handle(
                    chatRequest("gemma-4-e4b-ov", "slow"),
                    nullptr, nullptr);
            });
        std::this_thread::sleep_for(
            std::chrono::milliseconds(100));
        // Competing retries while busy: 503 each time, and no
        // start/stop churn at all.
        for (int i = 0; i < 3; i++)
        {
            auto competing = core.handle(
                chatRequest("gemma-4-12b-ov", "hi"), nullptr,
                nullptr);
            CHECK(competing.status == 503);
            CHECK(competing.retry_after_sec > 0);
            // Busy is a server-side condition, not a bad
            // request: VS Code showed "invalid request error
            // busy" for the old type.
            CHECK(competing.body.find("server_error") !=
                  std::string::npos);
            CHECK(competing.body.find("invalid_request_error") ==
                  std::string::npos);
            CHECK(competing.body.find("busy") !=
                  std::string::npos);
        }
        CHECK(backend.events.size() == 1 &&
              backend.events[0] == "start:gemma-4-e4b-ov");
        worker.join();
        CHECK(first.status == 200);
        // No proactive pending switch after generation ends.
        std::this_thread::sleep_for(
            std::chrono::milliseconds(300));
        CHECK(backend.running.count("gemma-4-e4b-ov") == 1);
        CHECK(backend.running.count("gemma-4-12b-ov") == 0);
        CHECK(backend.events.size() == 1);
        // The client's retry drives exactly one switch.
        forwarder.delay_ms = 0;
        auto retry = core.handle(
            chatRequest("gemma-4-12b-ov", "hi"), nullptr,
            nullptr);
        CHECK(retry.status == 200);
        CHECK(backend.events.size() == 3 &&
              backend.events[1] == "stop:gemma-4-e4b-ov" &&
              backend.events[2] == "start:gemma-4-12b-ov");
        // Asking the loaded model again starts/stops nothing.
        auto again = core.handle(
            chatRequest("gemma-4-12b-ov", "hi"), nullptr,
            nullptr);
        CHECK(again.status == 200);
        CHECK(backend.events.size() == 3);
    }

    // Router core: auth optional, disabled by default
    {
        FakeBackend backend;
        FakeForwarder forwarder;
        Config cfg = twoModelConfig();
        cfg.auth.enabled = true;
        RouterCore core(cfg, backend, forwarder, "test-key");
        CHECK(core.handle(chatRequest("gemma-4-e4b-ov", "hi"),
                          nullptr, nullptr)
                  .status == 401);
        HttpRequest ok_req = chatRequest("gemma-4-e4b-ov", "hi");
        ok_req.headers["authorization"] = "Bearer test-key";
        CHECK(core.handle(ok_req, nullptr, nullptr).status ==
              200);
        HttpRequest health;
        health.method = "GET";
        health.path = "/health";
        CHECK(core.handle(health, nullptr, nullptr).status ==
              200); // health stays open
    }

    // Router core: compaction rewrites messages, tools survive
    {
        FakeBackend backend;
        FakeForwarder forwarder;
        Config cfg = twoModelConfig();
        cfg.models[0].arc_budget = 2000;
        RouterCore core(cfg, backend, forwarder, "");
        std::string body =
            "{\"model\":\"gemma-4-e4b-ov\","
            "\"tools\":[{\"type\":\"function\","
            "\"function\":{\"name\":\"lookup\"}}],"
            "\"messages\":[";
        for (int i = 0; i < 40; i++)
        {
            body += "{\"role\":\"user\",\"content\":\"" +
                    std::string(300, 'x') + "\"},";
        }
        body += "{\"role\":\"user\",\"content\":\"last\"}]}";
        HttpRequest request;
        request.method = "POST";
        request.path = "/v1/chat/completions";
        request.body = body;
        auto r = core.handle(request, nullptr, nullptr);
        CHECK(r.status == 200);
        CHECK(forwarder.last_body.find("lookup") !=
              std::string::npos); // tools preserved
        CHECK(forwarder.last_body.find("[ARC arc:") !=
              std::string::npos); // citation injected
        CHECK(forwarder.last_body.find("last") !=
              std::string::npos); // recent suffix kept
        CHECK(forwarder.last_body.size() < body.size());
        // ARC endpoints see the stored bundle
        HttpRequest stats;
        stats.method = "GET";
        stats.path = "/arc/stats";
        auto st = core.handle(stats, nullptr, nullptr);
        CHECK(st.status == 200 &&
              st.body.find("\"entries\":0") == std::string::npos);
    }

    // Estimator: ASCII/JSON is not 2 bytes per token. The old
    // bytes/2 estimate made a VS Code "hello" (huge system
    // prompt + tool definitions, tiny user text) exceed the
    // 40960 budget and compaction refused it with 413.
    {
        CHECK(estimateTokens(std::string(30000, 'a')) <= 10000);
        std::string jp;
        for (int i = 0; i < 10000; i++)
        {
            jp += "\xe3\x81\x82"; // one JP char, 3 bytes
        }
        CHECK(estimateTokens(jp) <= 12000);
        CHECK(estimateTokens(jp) >= 8000); // still conservative
    }

    // Router core: VS Code style hello. Fixed overhead (system
    // prompt + tools) alone is over arc_budget but fits the
    // physical ctx, so it must pass with tools and system
    // intact, and max_tokens clamped to what is left.
    {
        FakeBackend backend;
        FakeForwarder forwarder;
        RouterCore core(twoModelConfig(), backend, forwarder, "");
        std::string body =
            "{\"model\":\"gemma-4-e4b-ov\",\"max_tokens\":32768,"
            "\"tools\":[{\"type\":\"function\",\"function\":"
            "{\"name\":\"lookup\",\"description\":\"" +
            std::string(90000, 't') +
            "\"}}],\"messages\":[{\"role\":\"system\","
            "\"content\":\"SYSHEAD" +
            std::string(40000, 's') +
            "\"},{\"role\":\"user\",\"content\":\"hello\"}]}";
        HttpRequest request;
        request.method = "POST";
        request.path = "/v1/chat/completions";
        request.body = body;
        auto r = core.handle(request, nullptr, nullptr);
        CHECK(r.status == 200);
        CHECK(forwarder.last_body.find("lookup") !=
              std::string::npos); // tools not dropped
        CHECK(forwarder.last_body.find("SYSHEAD") !=
              std::string::npos); // system not bundled away
        CHECK(forwarder.last_body.find("hello") !=
              std::string::npos);
        // Generation allowance clamped below the request and
        // above zero instead of refusing the whole request.
        size_t pos = forwarder.last_body.find("\"max_tokens\":");
        CHECK(pos != std::string::npos);
        if (pos != std::string::npos)
        {
            int clamped = std::stoi(
                forwarder.last_body.substr(pos + 13));
            CHECK(clamped > 0 && clamped < 32768);
        }
    }

    // Compactor: fixed overhead over budget, long history.
    // History is bundled down to the hard limit; the system
    // prompt and tools stay. Past the hard limit the refusal
    // carries the breakdown instead of a bare 413.
    {
        MemoryArcStore store;
        std::vector<Message> msgs;
        msgs.push_back(
            {"system", std::string(40000, 's'), "", false});
        for (int i = 0; i < 40; i++)
        {
            msgs.push_back({"user", std::string(3000, 'x'),
                            "", false});
        }
        msgs.push_back({"user", "hello", "", false});
        std::string tools(90000, 't');
        CompactOptions opt;
        opt.budget_tokens = 40960;
        opt.hard_limit_tokens = 64512;
        auto r = compact(store, msgs, tools, opt);
        CHECK(r.fixed_tokens > opt.budget_tokens);
        CHECK(r.ok);
        CHECK(r.after_tokens <= opt.hard_limit_tokens);
        CHECK(r.kept_prefix == 1);
        CHECK(r.messages[0].role == "system" &&
              r.messages[0].content.size() == 40000);
        CHECK(r.stored > 0);

        // Fixed overhead alone past the hard limit: refuse with
        // numbers, tools still not dropped to make it fit.
        std::vector<Message> hello = {
            {"system", std::string(120000, 's'), "", false},
            {"user", "hello", "", false}};
        auto r2 = compact(store, hello, tools, opt);
        CHECK(!r2.ok);
        CHECK(r2.error.find("tools") != std::string::npos);
        CHECK(r2.error.find("hard limit") != std::string::npos);
        CHECK(r2.tools_tokens > 0 && r2.fixed_tokens > 0);
    }

    // Compactor: recent suffix alone too large keeps fewer
    // messages instead of refusing; split never orphans a
    // tool result from its tool_calls.
    {
        MemoryArcStore store;
        std::vector<Message> msgs;
        for (int i = 0; i < 6; i++)
        {
            msgs.push_back({"user", std::string(6000, 'x'),
                            "", false});
        }
        msgs.push_back({"user", "hello", "", false});
        CompactOptions opt;
        opt.budget_tokens = 2000;
        opt.hard_limit_tokens = 10000;
        auto r = compact(store, msgs, "", opt);
        CHECK(r.ok);
        CHECK(r.kept_recent == 1);
        CHECK(r.messages.back().content == "hello");

        std::vector<Message> tool_msgs;
        for (int i = 0; i < 3; i++)
        {
            tool_msgs.push_back({"user", std::string(3000, 'x'),
                                 "", false});
        }
        tool_msgs.push_back({"assistant", "",
                             std::string(300, 'c'), false});
        tool_msgs.push_back({"tool", "result", "", false});
        tool_msgs.push_back({"user", "next", "", false});
        opt.budget_tokens = 1500;
        opt.keep_recent = 2;
        auto r2 = compact(store, tool_msgs, "", opt);
        CHECK(r2.ok);
        CHECK(r2.kept_recent == 3); // assistant pulled back in
    }

    // Config: [router] section
    {
        ConfigParser parser;
        Config cfg;
        std::string error;
        bool ok = parser.parse(
            "[router]\nhost=127.0.0.1\nport=8090\n"
            "startup_timeout_sec=600\nlog_dir=logs\n"
            "[model:gemma-4-12b-ov]\nbackend=openvino\n"
            "port=8084\n",
            cfg, error);
        CHECK(ok);
        CHECK(cfg.router.port == 8090);
        CHECK(cfg.router.startup_timeout_sec == 600);
        CHECK(cfg.router.log_dir == "logs");
    }

    // JSON: unknown fields survive a round trip
    {
        JsonCodec codec;
        Json root;
        std::string error;
        CHECK(codec.parse(
            "{\"tools\":[{\"name\":\"t\"}],\"n\":1.50,"
            "\"s\":\"a\\nb\"}",
            root, error));
        std::string out = codec.serialize(root);
        CHECK(out.find("tools") != std::string::npos);
        CHECK(out.find("1.50") != std::string::npos);
    }

    // OpenVINO backend: no silent empty output. On the B580
    // machine the GPU ran, its memory was freed, and VS Code
    // showed nothing with a 0-byte log (2026-12-31). An empty
    // generation must be an explicit error, text returned
    // without streamer calls must still reach the client,
    // and a failed streaming generation must emit an error
    // chunk instead of a bare [DONE].
    {
        FakeEngine* engine = new FakeEngine();
        OpenVinoBackend backend(
            "gemma4-ov",
            std::unique_ptr<TextEngine>(engine));
        std::string error;
        std::string response;
        CHECK(backend.load("<model-dir>", "GPU", error));

        engine->empty = true;
        CHECK(backend.handleChat(
                  "{\"model\":\"gemma4-ov\",\"messages\":"
                  "[{\"role\":\"user\",\"content\":\"hello\"}]}",
                  response) == 503);
        CHECK(response.find("generation_empty") !=
              std::string::npos);

        std::string streamed;
        auto on_chunk = [&streamed](const std::string& chunk)
        {
            streamed += chunk;
            return true;
        };
        CHECK(backend.handleChatStream(
                  "{\"model\":\"gemma4-ov\",\"stream\":true,"
                  "\"messages\":[{\"role\":\"user\","
                  "\"content\":\"hello\"}]}",
                  on_chunk, response) == 503);
        CHECK(streamed.find("generation_empty") !=
              std::string::npos);
        CHECK(streamed.find("[DONE]") != std::string::npos);
        engine->empty = false;

        // Engine returns text but never calls the streamer:
        // the text must not be discarded.
        engine->silent_stream = true;
        streamed.clear();
        CHECK(backend.handleChatStream(
                  "{\"model\":\"gemma4-ov\",\"stream\":true,"
                  "\"messages\":[{\"role\":\"user\","
                  "\"content\":\"hello\"}]}",
                  on_chunk, response) == 200);
        CHECK(streamed.find("echo:hello") !=
              std::string::npos);
        CHECK(streamed.find("[DONE]") != std::string::npos);
        engine->silent_stream = false;

        // Generation failure mid-stream: error chunk, not
        // silence.
        engine->fail = true;
        streamed.clear();
        CHECK(backend.handleChatStream(
                  "{\"model\":\"gemma4-ov\",\"stream\":true,"
                  "\"messages\":[{\"role\":\"user\","
                  "\"content\":\"hello\"}]}",
                  on_chunk, response) == 503);
        CHECK(streamed.find("generation_failed") !=
              std::string::npos);
        CHECK(streamed.find("[DONE]") != std::string::npos);
        engine->fail = false;
    }

    // Router core: a backend error answer to a streaming
    // request is not forwarded as an SSE head, and a backend
    // dying mid-stream produces an error chunk on the open
    // stream instead of a second HTTP response appended to
    // it (which the client silently discards).
    {
        FakeBackend backend;
        FakeForwarder forwarder;
        RouterCore core(twoModelConfig(), backend, forwarder,
                        "");
        HttpRequest stream_req =
            chatRequest("gemma-4-e4b-ov", "hello");
        stream_req.body =
            "{\"model\":\"gemma-4-e4b-ov\",\"stream\":true,"
            "\"messages\":[{\"role\":\"user\","
            "\"content\":\"hello\"}]}";
        std::string streamed;
        bool head_sent = false;
        auto on_head = [&head_sent](int, const std::string&)
        {
            head_sent = true;
            return true;
        };
        auto on_chunk = [&streamed](const std::string& chunk)
        {
            streamed += chunk;
            return true;
        };

        forwarder.error_status = true;
        auto r1 = core.handle(stream_req, on_head, on_chunk);
        CHECK(r1.status == 503);
        CHECK(!r1.streamed);
        CHECK(!head_sent);
        CHECK(r1.body.find("generation failed") !=
              std::string::npos);
        forwarder.error_status = false;

        forwarder.die_mid_stream = true;
        streamed.clear();
        head_sent = false;
        auto r2 = core.handle(stream_req, on_head, on_chunk);
        CHECK(head_sent);
        CHECK(r2.streamed);
        CHECK(streamed.find("backend_unreachable") !=
              std::string::npos);
        CHECK(streamed.find("[DONE]") != std::string::npos);
        forwarder.die_mid_stream = false;

        // Stream ends without [DONE]: the backend died and
        // the close-delimited body made transport look fine.
        // The client must get an error chunk, not silence.
        forwarder.no_done = true;
        streamed.clear();
        auto r3 = core.handle(stream_req, on_head, on_chunk);
        CHECK(r3.streamed);
        CHECK(streamed.find("backend_unreachable") !=
              std::string::npos);
        CHECK(streamed.find("[DONE]") != std::string::npos);
        forwarder.no_done = false;

        // [DONE] with no content at all: explicit error
        // chunk before the terminator.
        forwarder.done_empty = true;
        streamed.clear();
        auto r4 = core.handle(stream_req, on_head, on_chunk);
        CHECK(r4.streamed);
        CHECK(streamed.find("generation_empty") !=
              std::string::npos);
        CHECK(streamed.find("generation_empty") <
              streamed.find("[DONE]"));
        forwarder.done_empty = false;

        // Non-streaming 200 with an empty body is an error,
        // not a silent empty answer.
        forwarder.empty_body = true;
        auto r5 = core.handle(
            chatRequest("gemma-4-e4b-ov", "hello"), nullptr,
            nullptr);
        CHECK(r5.status == 502);
        CHECK(r5.body.find("backend_empty_response") !=
              std::string::npos);
        forwarder.empty_body = false;
    }

    std::cout << passed << "/" << total << " passed\n";
    return passed == total ? 0 : 1;
}
