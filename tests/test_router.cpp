#include "router/arc.hpp"
#include "router/compactor.hpp"
#include "router/config.hpp"
#include "router/openai.hpp"
#include "router/openvino_backend.hpp"
#include "router/switcher.hpp"
#include <iostream>
#include <string>
#include <memory>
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
        result.text = "echo:" + messages.back().content;
        if (params.max_new_tokens > 0 &&
            static_cast<int>(result.text.size()) > params.max_new_tokens)
        {
            result.text.resize(
                static_cast<size_t>(params.max_new_tokens));
            result.finish_reason = "length";
        }
        if (on_token)
        {
            on_token(result.text);
        }
        result.ok = true;
        return result;
    }

private:
    bool loaded_ = false;
};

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
        CHECK(!sw.takePendingIfIdle().has_value());
        sw.generationFinished("qwen-maya");
        auto p = sw.takePendingIfIdle();
        CHECK(p && *p == "gemma");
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
    }

    std::cout << passed << "/" << total << " passed\n";
    return passed == total ? 0 : 1;
}
