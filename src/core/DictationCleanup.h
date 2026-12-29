#pragma once

#include "core/ILlmProvider.h"
#include "core/WorkerQueue.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>

// Issue #87: what one utterance's cleanup should do, decided per utterance
// by the platform layer (the Linux daemon derives it from the AppProfile of
// the window being dictated into). Both fields default to "no change".
struct CleanupContext {
    // False skips the model for this utterance: the text is returned as-is,
    // the same shape as a cleanup with no model available.
    bool use_llm = true;
    // Appended to the base prompt after the startup addendum, before the
    // dictated text.
    std::string prompt_addendum;
};

class DictationCleanup {
public:
    explicit DictationCleanup(ILlmProvider* llm);

    void SetEnabled(bool enabled);
    bool Enabled() const;
    void SetMinWords(int min_words);
    void SetTimeoutMs(int timeout_ms);
    void SetPromptAddendum(std::string addendum);
    // Issue #87: per-utterance context. Consulted once per utterance that
    // reaches the model, on the thread calling Process, and the answer is
    // captured by value for that utterance's task - unlike the startup-only
    // SetPromptAddendum knob it is never read across threads. Set it before
    // the engine thread exists (startup wiring); nullptr clears it.
    void SetContextSource(std::function<CleanupContext()> source);
    void SetPreserveSentinels(bool preserve);

    std::string Process(const std::string& raw);

    std::size_t GuardRejections() const;

private:
    std::string ComposePrompt(const std::string& raw, const std::string& utterance_addendum) const;
    std::string ApplyGuards(const std::string& raw, std::string cleaned) const;

    ILlmProvider* llm_;
    // P1-5: SetEnabled runs on the main thread (SIGHUP reload) while the
    // engine thread's Process() reads it - atomic so the reload never
    // tears the read. W03-6: preserve_sentinels_ is written per utterance
    // (TextPipeline::Process on the engine thread) while the WorkerQueue
    // thread's ComposePrompt reads it; on the timeout escape path Process
    // can return while an older task is still queued/running, so a later
    // utterance's store can overlap a still-live task's load - atomic for
    // the same reason enabled_ is. min_words_/timeout_ms_/prompt_addendum_
    // remain startup-only knobs written before the engine thread exists.
    std::atomic<bool> enabled_{true};
    int min_words_ = 4;
    int timeout_ms_ = 2000;
    std::string prompt_addendum_;
    std::function<CleanupContext()> context_source_;
    std::atomic<bool> preserve_sentinels_{false};
    WorkerQueue worker_;
    std::shared_ptr<std::atomic<std::size_t>> guard_rejections_;
};
