#pragma once

#include "core/IInferenceProvider.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// W03-5: optional hook for STT providers that keep per-utterance state. The
// streaming layer transcribes one utterance as several TranscribeWithPrompt
// calls (one per committed segment plus the tail), which hides the
// utterance boundary from a plain IInferenceProvider. Providers that decide
// routing per utterance (SttRouter: once a cloud attempt failed, the rest
// of that utterance stays on local - README's fallback promise) implement
// this listener so StreamingDictator can flag every utterance start.
// StreamingDictator discovers it with a dynamic_cast on its provider; a
// provider without per-utterance state (every local stack and test fake)
// simply does not implement it and behaves exactly as before.
class IUtteranceListener {
public:
    virtual ~IUtteranceListener() = default;
    virtual void OnUtteranceBegin() = 0;
};

class StreamingDictator {
public:
    explicit StreamingDictator(IInferenceProvider& stt);
    ~StreamingDictator();

    StreamingDictator(const StreamingDictator&) = delete;
    StreamingDictator& operator=(const StreamingDictator&) = delete;

    void Begin();
    void CommitSegment(std::vector<float> pcm);
    bool Finish(const std::vector<float>& tail_pcm, std::string& out_text);
    void Cancel();

    std::size_t CommittedCount() const;
    std::size_t PendingCount() const;

    static std::string JoinTexts(const std::string& a, const std::string& b);
    static std::string TruncateContext(const std::string& text, std::size_t max_chars = 200);

private:
    void Loop();

    IInferenceProvider& stt_;
    // W03-5: non-null when stt_ also implements IUtteranceListener;
    // Begin() then flags the new utterance so the provider can reset its
    // per-utterance state (SttRouter's cloud latch).
    IUtteranceListener* utterance_listener_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::vector<float>> queue_;
    std::string partial_;
    std::string context_;
    bool busy_ = false;
    bool failed_ = false;
    bool canceled_ = false;
    bool stopped_ = false;
    std::uint64_t generation_ = 0;
    std::size_t committed_ = 0;
};
