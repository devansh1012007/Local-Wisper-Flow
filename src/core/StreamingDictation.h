#pragma once

#include "core/IInferenceProvider.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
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
    // Issue #52 (live partial transcript): optional observer notified each
    // time a committed segment's transcription lands, with the accumulated
    // text of the session's committed segments (the same string Finish()
    // will hand back for the streaming part). Called on this class's worker
    // thread, WITH the internal mutex held - that lock is what orders the
    // notifications against Cancel()/Begin(), so a sink can never see a
    // partial after its clear callback. The observer must not call back
    // into StreamingDictator (self-deadlock on the held mutex). Passed at
    // construction so the worker thread can never observe a mid-session
    // swap; a default (unset) observer keeps every pre-#52 behavior.
    using PartialObserver = std::function<void(const std::string&)>;

    explicit StreamingDictator(IInferenceProvider& stt,
                                PartialObserver partial_observer = {});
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
    // Issue #52: see PartialObserver above; read on the worker thread only
    // (segments - and therefore notifications - only exist between Begin()
    // and Cancel/Finish, and the engine installs it at construction).
    PartialObserver partial_observer_;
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
