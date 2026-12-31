#include "router/openvino_backend.hpp"
#include <exception>
#include <new>
#include <utility>

// Real engine: compiled only when CMake option
// MODEL_ROUTER_OPENVINO=ON found the OpenVINO GenAI package.
// Otherwise a stub reports the reason explicitly, so the rest of
// the project (router, OpenAI-compatible conversion, tests) builds
// and runs without the SDK and without any model file.
//
// The GenAI C++ API used here (LLMPipeline + ChatHistory +
// GenerationConfig) follows the current upstream headers. It has
// not been verified on the B580 machine yet; check the installed
// GenAI version there first if this file fails to compile.

#if defined(MODEL_ROUTER_HAVE_OPENVINO)
#include "openvino/genai/llm_pipeline.hpp"
#include <filesystem>
#include <memory>
#endif

namespace router
{
namespace
{

#if defined(MODEL_ROUTER_HAVE_OPENVINO)

class OpenVinoGenAiEngine : public TextEngine
{
public:
    bool load(const std::string& model_dir, const std::string& device,
              std::string& error) override
    {
        try
        {
            // model_dir holds the converted IR model (xml/bin),
            // tokenizer and generation config. The pipeline applies
            // the model's chat template to ChatHistory messages.
            pipe_.reset(new ov::genai::LLMPipeline(
                std::filesystem::path(model_dir), device));
            error.clear();
            return true;
        }
        catch (const std::bad_alloc&)
        {
            throw;
        }
        catch (const std::exception& e)
        {
            pipe_.reset();
            error = e.what();
            return false;
        }
    }

    bool loaded() const override
    {
        return pipe_ != nullptr;
    }

    GenerationResult generate(
        const std::vector<ChatMessage>& messages,
        const GenerationParams& params,
        const std::function<bool(const std::string&)>& on_token) override
    {
        GenerationResult result;
        if (pipe_ == nullptr)
        {
            result.error = "model is not loaded";
            return result;
        }
        try
        {
            ov::genai::ChatHistory history;
            for (const ChatMessage& message : messages)
            {
                history.push_back({{"role", message.role},
                                   {"content", message.content}});
            }
            ov::genai::GenerationConfig config;
            if (params.max_new_tokens > 0)
            {
                config.max_new_tokens =
                    static_cast<size_t>(params.max_new_tokens);
            }
            if (params.temperature >= 0)
            {
                config.temperature =
                    static_cast<float>(params.temperature);
                config.do_sample = params.temperature > 0;
            }
            if (params.top_p >= 0)
            {
                config.top_p = static_cast<float>(params.top_p);
            }
            ov::genai::DecodedResults decoded;
            if (on_token)
            {
                auto streamer = [&on_token](std::string piece)
                {
                    if (on_token(piece))
                    {
                        return ov::genai::StreamingStatus::RUNNING;
                    }
                    else
                    {
                        return ov::genai::StreamingStatus::STOP;
                    }
                };
                decoded = pipe_->generate(history, config, streamer);
            }
            else
            {
                decoded = pipe_->generate(history, config);
            }
            if (!decoded.texts.empty())
            {
                result.text = decoded.texts[0];
            }
            result.finish_reason = "stop";
            if (!decoded.finish_reasons.empty() &&
                decoded.finish_reasons[0] ==
                    ov::genai::GenerationFinishReason::LENGTH)
            {
                result.finish_reason = "length";
            }
            result.ok = true;
            return result;
        }
        catch (const std::bad_alloc&)
        {
            throw;
        }
        catch (const std::exception& e)
        {
            result.error = e.what();
            return result;
        }
    }

private:
    std::unique_ptr<ov::genai::LLMPipeline> pipe_;
};

#else

class StubEngine : public TextEngine
{
public:
    bool load(const std::string& model_dir, const std::string& device,
              std::string& error) override
    {
        (void)model_dir;
        (void)device;
        error =
            "built without OpenVINO GenAI; rebuild with "
            "-DMODEL_ROUTER_OPENVINO=ON after installing the "
            "OpenVINO GenAI C++ package (setupvars / "
            "CMAKE_PREFIX_PATH)";
        return false;
    }

    bool loaded() const override
    {
        return false;
    }

    GenerationResult generate(
        const std::vector<ChatMessage>& messages,
        const GenerationParams& params,
        const std::function<bool(const std::string&)>& on_token) override
    {
        (void)messages;
        (void)params;
        (void)on_token;
        GenerationResult result;
        result.error = "model is not loaded (stub engine)";
        return result;
    }
};

#endif

} // namespace

std::unique_ptr<TextEngine> makeOpenVinoEngine()
{
#if defined(MODEL_ROUTER_HAVE_OPENVINO)
    return std::unique_ptr<TextEngine>(new OpenVinoGenAiEngine());
#else
    return std::unique_ptr<TextEngine>(new StubEngine());
#endif
}

} // namespace router
