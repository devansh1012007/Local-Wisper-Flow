#include "stt/LocalWhisperProvider.h"

#include "core/Log.h"
#include "whisper.h"

#include <stdexcept>

namespace {

constexpr std::size_t kMaxPromptChars = 600;

whisper_context* LoadModel(const std::string& model_path) {
    whisper_context_params params = whisper_context_default_params();
    whisper_context* ctx = whisper_init_from_file_with_params(model_path.c_str(), params);
    if (ctx == nullptr) {
        throw std::runtime_error("LocalWhisperProvider: failed to load model '" + model_path + "'");
    }
    return ctx;
}

std::string MergePrompt(const std::string& prefix, const std::string& context) {
    std::string combined = prefix;
    std::string ctx = context;
    while (combined.size() + ctx.size() + 1 > kMaxPromptChars && !ctx.empty()) {
        const std::size_t space = ctx.find(' ');
        if (space == std::string::npos) {
            ctx.clear();
        } else {
            ctx = ctx.substr(space + 1);
        }
    }
    if (!ctx.empty()) {
        if (!combined.empty()) {
            combined += " ";
        }
        combined += ctx;
    }
    if (combined.size() > kMaxPromptChars) {
        lwf::Log::Debug("whisper prompt truncated to " + std::to_string(kMaxPromptChars) + " chars");
        combined = combined.substr(0, kMaxPromptChars);
    }
    return combined;
}

}

LocalWhisperProvider::LocalWhisperProvider(const std::string& model_path)
    : model_path_(model_path), ctx_(LoadModel(model_path)), loaded_(ctx_ != nullptr) {}

LocalWhisperProvider::~LocalWhisperProvider() {
    Unload();
}

void LocalWhisperProvider::Unload() {
    const std::lock_guard<std::mutex> lock(whisper_mutex_);
    if (ctx_ == nullptr) {
        throw std::runtime_error("LocalWhisperProvider: model is unloaded (sleep mode)");
    }
    if (ctx_ != nullptr) {
        whisper_free(ctx_);
        ctx_ = nullptr;
        loaded_.store(false, std::memory_order_release);
        lwf::Log::Info("LocalWhisperProvider: model unloaded (sleep mode)");
    }
}

bool LocalWhisperProvider::Reload() {
    const std::lock_guard<std::mutex> lock(whisper_mutex_);
    if (ctx_ != nullptr) {
        loaded_.store(true, std::memory_order_release);
        return true;
    }
    try {
        ctx_ = LoadModel(model_path_);
        loaded_.store(ctx_ != nullptr, std::memory_order_release);
        lwf::Log::Info("LocalWhisperProvider: model reloaded from sleep");
        return ctx_ != nullptr;
    } catch (const std::exception& e) {
        lwf::Log::Error(std::string("LocalWhisperProvider: reload failed: ") + e.what());
        loaded_.store(false, std::memory_order_release);
        return false;
    }
}

void LocalWhisperProvider::SetPromptPrefix(std::string prefix) {
    // #24: called from the settings/reload thread (SIGHUP reload,
    // ApplySettings rebuild) while the worker thread reads the prefix inside
    // RunWhisper, so the write takes the prefix mutex - the same shape the
    // language hint uses. whisper_mutex_ would work too but would block this
    // caller for the length of an in-flight whisper_full.
    const std::lock_guard<std::mutex> lock(prompt_prefix_mutex_);
    prompt_prefix_ = std::move(prefix);
}

void LocalWhisperProvider::SetLanguage(const std::string& language) {
    const std::lock_guard<std::mutex> lock(language_mutex_);
    language_ = language;
}

void LocalWhisperProvider::RequestCancel() {
    // R17-2: bump the generation. In-flight calls abort on the next poll;
    // calls that start later snapshot the new generation and run normally,
    // so nothing needs to be reset inside RunWhisper.
    cancel_generation_.fetch_add(1, std::memory_order_acq_rel);
}

std::string LocalWhisperProvider::Transcribe(const std::vector<float>& audio_pcm) {
    return RunWhisper(audio_pcm, {});
}

std::string LocalWhisperProvider::TranscribeWithPrompt(const std::vector<float>& audio_pcm,
                                                       const std::string& prompt) {
    return RunWhisper(audio_pcm, prompt);
}

std::string LocalWhisperProvider::RunWhisper(const std::vector<float>& audio_pcm,
                                             const std::string& prompt) {
    if (ctx_ == nullptr) {
        throw std::runtime_error("LocalWhisperProvider: context not initialized");
    }
    if (audio_pcm.empty()) {
        return {};
    }

    // R17-2: snapshot the cancel generation *before* acquiring the lock, so a
    // cancel that lands while this call waits for an in-flight transcription
    // also aborts this one.
    struct AbortState {
        const std::atomic<std::uint64_t>* source;
        std::uint64_t token;
    };
    AbortState abort_state{&cancel_generation_, cancel_generation_.load(std::memory_order_acquire)};

    // R17-2: whisper_full must not run concurrently on the shared ctx_
    // (one-shot Transcribe and the streaming path both funnel through here).
    const std::lock_guard<std::mutex> whisper_lock(whisper_mutex_);

    whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.translate = false;
    params.print_progress = false;
    params.print_special = false;
    params.print_realtime = false;
    params.print_timestamps = false;
    params.no_context = true;
    params.abort_callback = [](void* data) -> bool {
        const auto* state = static_cast<const AbortState*>(data);
        return state == nullptr ||
               state->source->load(std::memory_order_acquire) != state->token;
    };
    params.abort_callback_user_data = &abort_state;

    // R17-1: forward the configured language ("" / "auto" keep whisper's
    // auto-detection, which is what params.language == nullptr selects).
    std::string language;
    {
        const std::lock_guard<std::mutex> lock(language_mutex_);
        language = language_;
    }
    params.language = (language.empty() || language == "auto") ? nullptr : language.c_str();

    // #24: snapshot the prefix under its own mutex. The settings thread may
    // swap it while a transcription runs; the copy is taken under
    // whisper_mutex_, and SetPromptPrefix only ever takes prompt_prefix_mutex_,
    // so there is no lock-order cycle between the two.
    std::string prompt_prefix;
    {
        const std::lock_guard<std::mutex> lock(prompt_prefix_mutex_);
        prompt_prefix = prompt_prefix_;
    }
    const std::string merged = MergePrompt(prompt_prefix, prompt);
    if (!merged.empty()) {
        params.initial_prompt = merged.c_str();
    }

    if (whisper_full(ctx_, params, audio_pcm.data(), static_cast<int>(audio_pcm.size())) != 0) {
        if (cancel_generation_.load(std::memory_order_acquire) != abort_state.token) {
            throw std::runtime_error("LocalWhisperProvider: transcription cancelled");
        }
        throw std::runtime_error("LocalWhisperProvider: whisper_full failed");
    }

    std::string text;
    const int segment_count = whisper_full_n_segments(ctx_);
    for (int i = 0; i < segment_count; ++i) {
        const char* segment = whisper_full_get_segment_text(ctx_, i);
        if (segment != nullptr) {
            text += segment;
        }
    }
    return text;
}

std::string LocalWhisperProvider::ProcessText(const std::string& text, const std::string&) {
    return text;
}
