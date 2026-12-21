#pragma once

#include "core/IInferenceProvider.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct whisper_context;

class LocalWhisperProvider : public IInferenceProvider {
public:
    explicit LocalWhisperProvider(const std::string& model_path);
    ~LocalWhisperProvider() override;

    LocalWhisperProvider(const LocalWhisperProvider&) = delete;
    LocalWhisperProvider& operator=(const LocalWhisperProvider&) = delete;

    std::string Transcribe(const std::vector<float>& audio_pcm) override;
    std::string TranscribeWithPrompt(const std::vector<float>& audio_pcm,
                                     const std::string& prompt) override;
    std::string ProcessText(const std::string& text, const std::string& instruction) override;
    void RequestCancel() override;

    void SetPromptPrefix(std::string prefix);

    // R17-1: language hint forwarded to whisper_full for both the one-shot
    // and the streaming entry paths (both funnel into RunWhisper). "" or
    // "auto" leave whisper's auto-detection on; anything else must be a
    // whisper language code (e.g. "en", "de").
    void SetLanguage(const std::string& language);

private:
    std::string RunWhisper(const std::vector<float>& audio_pcm, const std::string& prompt);

    whisper_context* ctx_ = nullptr;
    // R17-2: RequestCancel() bumps this generation instead of setting a flag
    // the next call would have to clear; a RunWhisper call is cancelled iff
    // the generation moved past the token it snapshotted at entry, so a
    // cancel that lands just before the call starts can no longer be erased.
    std::atomic<std::uint64_t> cancel_generation_{0};
    // R17-2: whisper_full must not run concurrently on one whisper_context;
    // serializes the one-shot and the streaming entry paths.
    std::mutex whisper_mutex_;
    std::mutex language_mutex_;
    std::string language_;  // guarded by language_mutex_
    std::string prompt_prefix_;
};
