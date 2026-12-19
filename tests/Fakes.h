#pragma once

#include "core/ErrorCode.h"
#include "core/IAudioCapture.h"
#include "core/IClock.h"
#include "core/IEngineSink.h"
#include "core/HistoryStore.h"
#include "core/ILlmProvider.h"
#include "core/IInferenceProvider.h"
#include "core/ITextInjector.h"
#include "core/IVadProvider.h"

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace lwf_test {

class FakeClock final : public IClock {
public:
    std::int64_t NowMs() const override {
        return now_ms_.load(std::memory_order_relaxed);
    }
    void Advance(std::int64_t ms) {
        now_ms_.fetch_add(ms, std::memory_order_relaxed);
    }

private:
    // Tests call Advance() on the test thread while a started engine's worker
    // thread reads NowMs() in Tick(); an atomic keeps both sides TSan-clean
    // (P1-5) without changing any call site.
    std::atomic<std::int64_t> now_ms_{1'000'000};
};

class FakeAudioCapture : public IAudioCapture {
public:
    void Start() override {
        start_count.fetch_add(1, std::memory_order_relaxed);
        capturing.store(true, std::memory_order_relaxed);
        const std::lock_guard<std::mutex> lock(mutex_);
        buffer_.clear();
    }

    void Stop() override {
        stop_count.fetch_add(1, std::memory_order_relaxed);
        capturing.store(false, std::memory_order_relaxed);
    }

    std::vector<float> GetRecordedAudio() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return buffer_;
    }

    void SetChunkSink(IAudioChunkSink* sink) override { sink_ = sink; }

    int SampleRate() const override { return sample_rate; }

    // Test-thread drive hook: appends the chunk to the recording and then
    // hands it to the engine's chunk sink. A started engine's worker thread
    // calls GetRecordedAudio()/Start() concurrently with this, so the buffer
    // itself is guarded by a mutex (P1-5).
    void Append(const std::vector<float>& samples) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            buffer_.insert(buffer_.end(), samples.begin(), samples.end());
        }
        if (sink_ != nullptr) {
            sink_->OnAudioChunk(samples.data(), samples.size());
        }
    }

    // Test-thread readout helpers; snapshot under the same mutex the engine
    // thread's Start()/GetRecordedAudio() path takes.
    std::vector<float> RecordedAudio() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return buffer_;
    }
    std::size_t RecordedSampleCount() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return buffer_.size();
    }

    std::atomic<int> start_count{0};
    std::atomic<int> stop_count{0};
    std::atomic<bool> capturing{false};
    int sample_rate = 16000;

private:
    mutable std::mutex mutex_;
    std::vector<float> buffer_;
    IAudioChunkSink* sink_ = nullptr;
};

class ScriptedVad final : public IVadProvider {
public:
    explicit ScriptedVad(bool speech) : speech_(speech) {}

    bool IsSpeech(const std::vector<float>&) override { return speech_; }

    void SetSpeech(bool speech) { speech_ = speech; }

private:
    std::atomic<bool> speech_;
};

class FakeStt final : public IInferenceProvider {
public:
    std::string transcript = "  hello   world  ";
    bool fail_transcribe = false;
    int transcribe_count = 0;

    std::string Transcribe(const std::vector<float>&) override {
        ++transcribe_count;
        if (fail_transcribe) {
            throw std::runtime_error("stt exploded");
        }
        if (on_transcribe) {
            on_transcribe();
        }
        return transcript;
    }

    std::string TranscribeWithPrompt(const std::vector<float>& pcm, const std::string& prompt) override {
        prompts.push_back(prompt);
        return Transcribe(pcm);
    }

    std::string ProcessText(const std::string& text, const std::string&) override { return text; }

    std::function<void()> on_transcribe;
    std::vector<std::string> prompts;
};

class PassthroughLlm final : public ILlmProvider {
public:
    std::string Process(const std::string& text, const std::string&) override { return text; }
};

class RecordingInjector final : public ITextInjector {
public:
    bool fail = false;
    std::vector<std::string> injected;

    void InjectText(const std::string& text) override {
        if (fail) {
            throw std::runtime_error("injector exploded");
        }
        injected.push_back(text);
    }
};

class RecordingSink final : public IEngineSink {
public:
    std::vector<std::string> statuses;
    std::vector<ErrorCode> errors;
    std::vector<std::string> error_details;
    std::vector<HistoryEntry> results;

    void OnStatus(const std::string& message) override { statuses.push_back(message); }

    void OnError(ErrorCode code, const std::string& detail) override {
        errors.push_back(code);
        error_details.push_back(detail);
    }

    void OnDictationResult(const HistoryEntry& entry) override { results.push_back(entry); }
};

class ScriptedLlm final : public ILlmProvider {
public:
    std::string reply;
    std::string last_prompt;
    std::string last_text;
    int call_count = 0;
    bool fail = false;

    std::string Process(const std::string& text, const std::string& system_prompt) override {
        ++call_count;
        last_text = text;
        last_prompt = system_prompt;
        if (fail) {
            throw std::runtime_error("llm exploded");
        }
        return reply;
    }
};

}
