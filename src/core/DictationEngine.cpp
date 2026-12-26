#include "core/DictationEngine.h"
#include "core/AudioGain.h"
#include "core/ErrorCode.h"
#include "core/HistoryStore.h"
#include "core/IToneFeedback.h"
#include "core/Log.h"
#include "core/InjectionException.h"
#include "core/IClock.h"
#include "core/CommandModeController.h"
#include "core/StreamingDictation.h"
#include "core/TextPipeline.h"
#include "core/WhisperText.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace {

State CurrentState(DictationFSM& fsm) {
    return fsm.GetCurrentState();
}

bool IsCapturingLike(State state) {
    return state == State::ARMED || state == State::CAPTURING;
}

// Issue #27: the states the worker passes through inside StopAndTranscribe
// (CAPTURING -> TRANSCRIBING -> POSTPROCESSING -> EMITTING). While the FSM
// sits in these, the worker cannot pop anything else from the queue.
bool IsBusyFinishing(State state) {
    return state == State::TRANSCRIBING || state == State::POSTPROCESSING ||
           state == State::EMITTING;
}

void FailToIdle(DictationFSM& fsm) {
    for (int i = 0; i < 4 && fsm.GetCurrentState() != State::IDLE; ++i) {
        fsm.TriggerEvent(Trigger::SST_FAILED);
    }
}

void CompleteToIdle(DictationFSM& fsm) {
    for (int i = 0; i < 4 && fsm.GetCurrentState() != State::IDLE; ++i) {
        fsm.TriggerEvent(Trigger::SST_COMPLETE);
    }
}

}

DictationEngine::DictationEngine(IAudioCapture& capture, IVadProvider* vad,
                                 IInferenceProvider& stt, TextPipeline& pipeline,
                                 ITextInjector& injector, DictationFSM& fsm, const IClock& clock,
                                 IEngineSink& sink, const EngineSettings& settings)
    : capture_(capture),
      vad_(vad),
      stt_(stt),
      pipeline_(pipeline),
      injector_(injector),
      fsm_(fsm),
      clock_(clock),
      sink_(sink),
      settings_(settings),
      streamer_(std::make_unique<StreamingDictator>(stt)) {
    capture_.SetChunkSink(this);
}

DictationEngine::~DictationEngine() {
    Stop();
}

void DictationEngine::Start() {
    if (running_.exchange(true)) {
        return;
    }
    // N-5: a Quit event ends the worker without anyone joining it (the worker
    // cannot join itself), so a leftover finished thread object may be
    // pending here. Join it before the move-assign below - assigning a new
    // thread onto a joinable one is std::terminate - and so the queue reopen
    // and sink re-attach happen after the old worker's Quit teardown. After
    // a plain Stop() the thread is already joined and this is a no-op.
    if (worker_.joinable()) {
        worker_.join();
    }
    // R01-6: a previous Stop() closed the queue; without reopening it here
    // PopFor() would satisfy its predicate on the closed flag alone and the
    // Run() loop would busy-spin.
    queue_.Reopen();
    // R06-1 companion: Stop() detaches this engine from the capture's chunk
    // sink; a restarted engine must re-attach or it would never see audio.
    capture_.SetChunkSink(this);
    worker_ = std::thread([this] { Run(); });
}

void DictationEngine::Stop() {
    running_.store(false);
    queue_.Close();
    // N-5: join on joinable, not on "was running" - a Quit event leaves a
    // finished worker behind (the worker cannot join itself) with running_
    // already false, and destroying a joinable thread object would call
    // std::terminate. Once joined the object is no longer joinable, which
    // keeps repeated Stop() calls idempotent.
    if (worker_.joinable()) {
        worker_.join();
    }
    TeardownCapture();
}

// N-5: the device-side half of an engine shutdown, shared by Stop() and the
// worker's Quit teardown in Run(). R06-1: whether or not a worker ever ran,
// a dying engine must not leave the capture device hot or keep the chunk
// sink pointed at itself - miniaudio would keep calling OnAudioChunk() on a
// destroyed object (use-after-free). Best effort and idempotent, so
// Stop()-dtor-Stop and destruction while ARMED/CAPTURING are all safe. The
// capture stops before the sink detaches, so once this returns no audio
// callback can observe the engine.
void DictationEngine::TeardownCapture() {
    try {
        capture_.Stop();
    } catch (const std::exception& e) {
        lwf::Log::Debug(std::string("capture stop during engine shutdown failed: ") + e.what());
    }
    capture_.SetChunkSink(nullptr);
}

void DictationEngine::Run() {
    while (running_.load()) {
        std::optional<EngineEvent> event = queue_.PopFor(20);
        if (event) {
            HandleEvent(*event);
            if (event->type == EngineEventType::Quit) {
                // N-5: an in-band Quit is a shutdown like Stop() - leave the
                // same stopped state (not running, queue closed, capture
                // stopped, sink detached, in that order so no audio callback
                // can race the detach) instead of silently dying with
                // running_ still true, a possibly hot mic and a dead loop.
                // Joining this thread stays with Start()/Stop(), which also
                // keeps Start() after Quit a defined restart.
                running_.store(false);
                queue_.Close();
                TeardownCapture();
                break;
            }
        }
        Tick();
    }
}

bool DictationEngine::ProcessOne(int timeout_ms) {
    std::optional<EngineEvent> event = queue_.PopFor(timeout_ms);
    if (!event) {
        Tick();
        return false;
    }
    HandleEvent(*event);
    Tick();
    return true;
}

void DictationEngine::PostEvent(EngineEventType type) {
    // W01-1: a Cancel must take effect the moment it is posted, not when the
    // busy worker finally pops it. Every production cancel source (Escape,
    // --trigger cancel, the GUI) funnels through this method; the worker
    // spends the whole transcribe->inject window inside the synchronous
    // StopAndTranscribe(), so a merely-queued Cancel used to run only after
    // the text was already injected (HandleCancel then saw IDLE and
    // returned). Flipping the cancel-requested state here makes the
    // mid-flight checkpoints in StopAndTranscribe observable, cancels the
    // streamer and prods the provider abort from the posting thread, while
    // the queued event still performs the state cleanup. BeginCapture()
    // resets the flag, so a stale posted Cancel cannot leak into a newly
    // started session (and the queue drains it before any later PttPress).
    if (type == EngineEventType::Cancel) {
        RequestCancel();
    }
    EngineEvent event;
    event.type = type;
    event.timestamp_ms = clock_.NowMs();
    // Issue #27: a hotkey event that lands while the worker is busy finishing
    // a dictation cannot be popped until that session returns to IDLE.
    // Pre-fix the stale pair was processed only afterwards: HandlePress saw
    // IDLE and started capture after the user had finished speaking, and
    // the queued release immediately discarded it - the next dictation was
    // lost with no feedback. The busy window now answers the event itself,
    // at post time: exactly one visible cue per posted event, emitted on
    // whichever thread calls PostEvent (the production hotkey poller; both
    // sink implementations are cross-thread-safe - Log's mutex,
    // AttentionBox's mutex). The events are also marked so the handlers
    // drain them as a no-op later instead of acting on audio that was never
    // recorded.
    //
    // P2 extension, same bug class: a hands-free TOGGLE pressed while busy
    // would pop after IDLE and start a stale hands-free session over audio
    // the user never spoke; a COMMAND-MODE hotkey would capture a stale
    // selection and hijack the next dictation into an LLM edit. Both get the
    // same mark and the same one-per-event cue. PasteLast is deliberately
    // NOT marked: it touches no session state (no FSM transition, no
    // capture, no session flags) and reads last_text_, which by the time it
    // drains holds the just-completed transcript - a delayed paste simply
    // re-injects the freshest text, which is exactly what the user asked
    // for, so dropping it would LOSE an action, not protect one.
    if (IsBusyFinishing(fsm_.CurrentState())) {
        switch (type) {
            case EngineEventType::PttPress:
                event.queued_while_busy = true;
                sink_.OnStatus("busy during transcription, press ignored");
                break;
            case EngineEventType::PttRelease:
                // The release half of a busy pair stays silent: the press
                // half already carried the pair's one cue.
                event.queued_while_busy = true;
                break;
            case EngineEventType::Toggle:
                event.queued_while_busy = true;
                sink_.OnStatus("busy during transcription, toggle ignored");
                break;
            case EngineEventType::CommandMode:
                event.queued_while_busy = true;
                sink_.OnStatus("busy during transcription, command mode ignored");
                break;
            default:
                // Cancel and Quit must never be dropped; PasteLast is safe
                // when delayed (see the comment above).
                break;
        }
    }
    queue_.Push(event);
}

void DictationEngine::RequestCancel() {
    cancel_requested_.store(true);
    if (streamer_) {
        streamer_->Cancel();
    }
}

void DictationEngine::OnAudioChunk(const float* samples, std::size_t frame_count) {
    float peak = 0.0f;
    for (std::size_t i = 0; i < frame_count; ++i) {
        peak = std::max(peak, std::fabs(samples[i]));
    }
    audio_level_.store(peak, std::memory_order_relaxed);

    const State state = CurrentState(fsm_);
    if (state != State::ARMED && state != State::CAPTURING) {
        return;
    }
    const std::int64_t before = total_samples_.fetch_add(static_cast<std::int64_t>(frame_count));
    chunk_count_.fetch_add(1, std::memory_order_relaxed);
    bool speech = true;
    if (vad_ == nullptr) {
        if (state == State::ARMED) {
            speech_started_.store(true);
            fsm_.TriggerEvent(Trigger::VAD_SPEECH);
        }
        last_speech_ms_.store(clock_.NowMs(), std::memory_order_relaxed);
    } else {
        speech = ScoreVadWindows(samples, frame_count, state == State::ARMED);
    }
    {
        // R21-1: the silence marker writes must not interleave with the
        // streaming commit's check-then-act (see MaybeCommitStreamingSegment).
        std::lock_guard<std::mutex> lock(commit_mutex_);
        if (speech) {
            speech_seen_.store(true);
            silence_start_samples_.store(-1);
        } else if (speech_seen_.load() && silence_start_samples_.load() == -1) {
            silence_start_samples_.store(before);
        }
    }
}

bool DictationEngine::ScoreVadWindows(const float* samples, std::size_t frame_count, bool armed) {
    {
        std::lock_guard<std::mutex> lock(vad_mutex_);
        vad_leftover_.insert(vad_leftover_.end(), samples, samples + frame_count);
    }
    bool speech = false;
    bool still_armed = armed;
    for (;;) {
        std::vector<float> window;
        {
            std::lock_guard<std::mutex> lock(vad_mutex_);
            if (vad_leftover_.size() < kVadWindowSamples) {
                break;
            }
            window.assign(vad_leftover_.begin(), vad_leftover_.begin() + kVadWindowSamples);
            vad_leftover_.erase(vad_leftover_.begin(), vad_leftover_.begin() + kVadWindowSamples);
        }
        bool window_speech = false;
        try {
            window_speech = vad_->IsSpeech(window);
        } catch (const std::exception&) {
            // R06-2/R20-1: a provider error must never escape the audio
            // callback (std::terminate through the C boundary). Score the
            // window as silence and keep capturing.
            window_speech = false;
        }
        if (!window_speech) {
            continue;
        }
        speech = true;
        speech_chunk_count_.fetch_add(1, std::memory_order_relaxed);
        last_speech_ms_.store(clock_.NowMs(), std::memory_order_relaxed);
        if (still_armed) {
            still_armed = false;
            speech_started_.store(true);
            fsm_.TriggerEvent(Trigger::VAD_SPEECH);
        }
    }
    return speech;
}

float DictationEngine::AudioLevel() const noexcept {
    return audio_level_.load(std::memory_order_relaxed);
}

void DictationEngine::SetHandsFree(bool enabled) {
    hands_free_.store(enabled);
}

void DictationEngine::SetCommandController(CommandModeController* controller) {
    command_ = controller;
}

void DictationEngine::SetToneFeedback(IToneFeedback* tones) {
    tones_ = tones;
}

void DictationEngine::SetSettings(const EngineSettings& settings) {
    std::lock_guard<std::mutex> lock(settings_mutex_);
    settings_ = settings;
}

EngineSettings DictationEngine::SettingsSnapshot() const {
    std::lock_guard<std::mutex> lock(settings_mutex_);
    return settings_;
}

void DictationEngine::EmitError(ErrorCode code, const std::string& detail) {
    if (SettingsSnapshot().sound_enabled) {
        PlayTone(ToneGenerator::ErrorTone());
    }
    sink_.OnError(code, detail);
}

void DictationEngine::PlayTone(const ToneGenerator::ToneSpec& spec) {
    if (tones_ != nullptr) {
        // D1/CR-005: read the CURRENT volume so tone loudness follows live
        // SetSettings() calls without a restart.
        tones_->Play(spec, SettingsSnapshot().sound_volume);
    }
}

void DictationEngine::HandleCommandMode(const EngineEvent& event) {
    // Issue #27: a command-mode hotkey observed in the busy window already
    // got its cue at post time; draining it here keeps a stale selection
    // capture from hijacking a session that never began. The IDLE-guard
    // below stays as defense in depth.
    if (event.queued_while_busy) {
        return;
    }
    const std::int64_t now_ms = event.timestamp_ms;
    if (CurrentState(fsm_) != State::IDLE || command_ == nullptr) {
        return;
    }
    if (!command_->BeginSelection()) {
        sink_.OnStatus("select some text first");
        return;
    }
    in_command_mode_.store(true);
    if (!fsm_.TriggerEvent(Trigger::HOTKEY_PRESS)) {
        in_command_mode_.store(false);
        command_->CancelPending();
        return;
    }
    BeginCapture(now_ms);
    sink_.OnStatus("command mode: speak the instruction");
}

std::string DictationEngine::LastText() const {
    std::lock_guard<std::mutex> lock(text_mutex_);
    return last_text_;
}

std::size_t DictationEngine::StreamedSegments() const {
    return streamer_ ? streamer_->CommittedCount() : 0;
}

void DictationEngine::MaybeCommitStreamingSegment() {
    const EngineSettings settings = SettingsSnapshot();
    if (!settings.streaming_stt || streamer_ == nullptr) {
        return;
    }
    std::vector<float> segment;
    {
        // R21-1: the commit decision is a check-then-act over shared stream
        // state (silence marker / committed offset / total). Serializing it
        // with the audio thread's marker updates (OnAudioChunk) and the tail
        // claim in StopAndTranscribe() means one pause can never commit twice
        // and committed segments stay disjoint from the tail.
        std::lock_guard<std::mutex> lock(commit_mutex_);
        const std::int64_t silence_start = silence_start_samples_.load();
        if (silence_start < 0) {
            return;
        }
        const std::int64_t total = total_samples_.load();
        const std::int64_t committed = committed_samples_.load();
        if (silence_start > total || committed > silence_start) {
            return;
        }
        int rate = capture_.SampleRate();
        if (rate <= 0) {
            rate = 16000;
        }
        const std::int64_t silence_ms = (total - silence_start) * 1000 / rate;
        const std::int64_t segment_ms = (silence_start - committed) * 1000 / rate;
        if (silence_ms < settings.streaming_pause_ms ||
            segment_ms < settings.streaming_min_segment_ms) {
            return;
        }
        const std::vector<float> all = capture_.GetRecordedAudio();
        if (silence_start > static_cast<std::int64_t>(all.size())) {
            return;
        }
        segment.assign(all.begin() + static_cast<std::ptrdiff_t>(committed),
                       all.begin() + static_cast<std::ptrdiff_t>(silence_start));
        committed_samples_.store(silence_start);
        silence_start_samples_.store(-1);
    }
    const std::size_t chunks = chunk_count_.load(std::memory_order_relaxed);
    if (settings.quiet_speech_boost && !segment.empty() && chunks > 0) {
        segment = AudioGain::NormalizeLoudness(
            segment, true,
            static_cast<double>(speech_chunk_count_.load(std::memory_order_relaxed)) /
                static_cast<double>(chunks));
    }
    streamer_->CommitSegment(std::move(segment));
}

std::vector<float> DictationEngine::TakeTail() {
    // Caller must hold commit_mutex_ so the committed offset read and the
    // recording snapshot are claimed atomically against streaming commits.
    const std::vector<float> all = capture_.GetRecordedAudio();
    const std::int64_t committed = committed_samples_.load();
    if (committed <= 0) {
        return all;
    }
    if (committed >= static_cast<std::int64_t>(all.size())) {
        return {};
    }
    return std::vector<float>(all.begin() + static_cast<std::ptrdiff_t>(committed), all.end());
}

void DictationEngine::HandleEvent(const EngineEvent& event) {
    switch (event.type) {
        case EngineEventType::PttPress:
            HandlePress(event);
            break;
        case EngineEventType::PttRelease:
            HandleRelease(event);
            break;
        case EngineEventType::Toggle:
            HandleToggle(event);
            break;
        case EngineEventType::CommandMode:
            HandleCommandMode(event);
            break;
        case EngineEventType::PasteLast:
            HandlePasteLast();
            break;
        case EngineEventType::Cancel:
            HandleCancel();
            break;
        case EngineEventType::Quit:
            break;
    }
}

void DictationEngine::HandlePress(const EngineEvent& event) {
    // Issue #27: a press that was observed while the engine was busy
    // already got its cue at post time. Beginning capture now - after the
    // user finished speaking, over audio that was never recorded - could
    // only produce a session that immediately discards.
    if (event.queued_while_busy) {
        return;
    }
    if (CurrentState(fsm_) != State::IDLE) {
        return;
    }
    if (!fsm_.TriggerEvent(Trigger::HOTKEY_PRESS)) {
        return;
    }
    BeginCapture(event.timestamp_ms);
}

void DictationEngine::HandleToggle(const EngineEvent& event) {
    // Issue #27: a toggle observed while the engine was busy already got its
    // cue at post time. Popping it after the session returned to IDLE would
    // start a stale hands-free session over audio the user never spoke.
    if (event.queued_while_busy) {
        return;
    }
    const std::int64_t now_ms = event.timestamp_ms;
    const State state = CurrentState(fsm_);
    if (state == State::IDLE) {
        SetHandsFree(true);
        if (!fsm_.TriggerEvent(Trigger::HOTKEY_PRESS)) {
            return;
        }
        BeginCapture(now_ms);
        return;
    }
    if (IsCapturingLike(state)) {
        SetHandsFree(false);
        if (state == State::CAPTURING) {
            StopAndTranscribe(now_ms, false);
        } else {
            DiscardCapture("hands-free stopped before speech");
        }
    }
}

void DictationEngine::HandleRelease(const EngineEvent& event) {
    // Issue #27: the release half of a pair that arrived while the engine
    // was busy. The press half was dropped (with its cue), so draining the
    // release here keeps the pair inert instead of stop-and-transcribing a
    // session it never started.
    if (event.queued_while_busy) {
        return;
    }
    const std::int64_t now_ms = event.timestamp_ms;
    const State state = CurrentState(fsm_);
    if (state == State::CAPTURING) {
        StopAndTranscribe(now_ms, false);
        return;
    }
    if (state == State::ARMED) {
        const bool too_short = (now_ms - press_ms_) < SettingsSnapshot().min_hold_ms;
        SetHandsFree(false);
        DiscardCapture(too_short ? "tap shorter than the minimum hold time"
                                 : "no speech detected");
    }
}

void DictationEngine::BeginCapture(std::int64_t now_ms) {
    press_ms_ = now_ms;
    capture_start_ms_ = now_ms;
    last_speech_ms_.store(now_ms, std::memory_order_relaxed);
    chunk_count_.store(0, std::memory_order_relaxed);
    speech_chunk_count_.store(0, std::memory_order_relaxed);
    speech_started_.store(false);
    cancel_requested_.store(false);
    {
        // R21-1/R06-3: reset the shared stream state under the same lock the
        // audio thread's marker updates and the commit decision use.
        std::lock_guard<std::mutex> lock(commit_mutex_);
        total_samples_.store(0);
        silence_start_samples_.store(-1);
        committed_samples_.store(0);
        speech_seen_.store(false);
    }
    {
        std::lock_guard<std::mutex> lock(vad_mutex_);
        vad_leftover_.clear();
    }
    if (streamer_) {
        streamer_->Begin();
    }
    const EngineSettings settings = SettingsSnapshot();
    try {
        capture_.Start();
        if (settings.sound_enabled) {
            PlayTone(ToneGenerator::StartTone());
        }
    } catch (const std::exception& e) {
        EmitError(ErrorCode::MicUnavailable, e.what());
        // R01-2: the session is over - a stale command-mode flag would hijack
        // the NEXT dictation into an LLM edit.
        ClearCommandMode();
        if (CurrentState(fsm_) == State::ARMED) {
            fsm_.TriggerEvent(Trigger::HOTKEY_RELEASE);
        }
    }
}

void DictationEngine::StopAndTranscribe(std::int64_t now_ms, bool timeout_fired) {
    (void)timeout_fired;
    // R01-4: every session exit clears hands-free, or a later push-to-talk
    // session would be auto-ended by the stale flag.
    SetHandsFree(false);
    try {
        capture_.Stop();
    } catch (const std::exception& e) {
        lwf::Log::Debug(std::string("capture stop during transcribe failed: ") + e.what());
    }
    const EngineSettings settings = SettingsSnapshot();
    if (settings.sound_enabled) {
        PlayTone(ToneGenerator::StopTone());
    }
    const std::vector<float> full = capture_.GetRecordedAudio();
    if (CurrentState(fsm_) == State::CAPTURING) {
        if (timeout_fired) {
            fsm_.TriggerEvent(Trigger::TIMEOUT);
        } else {
            fsm_.TriggerEvent(Trigger::HOTKEY_RELEASE);
        }
    }
    if (full.size() < static_cast<std::size_t>(settings.min_tap_samples)) {
        sink_.OnStatus("tap ignored: recording too short");
        ClearCommandMode();
        FailToIdle(fsm_);
        return;
    }

    // W01-3: min_hold_ms now also gates a CAPTURING release - the setting
    // used to only pick the ARMED discard message, so any hold that caught
    // a speech window was transcribed no matter how short (the real gate
    // was the invisible min_tap_samples floor of 100 ms). The effective
    // hold is the longer of the wall-clock hold and the recorded audio
    // duration: a capture can never have recorded more audio than the
    // hold lasted, so in production both measures agree and this is the
    // plain press-to-release hold; taking the max merely keeps the check
    // robust against clock anomalies (and against test clocks that do not
    // tick while long recordings are appended).
    {
        int rate = capture_.SampleRate();
        if (rate <= 0) {
            rate = 16000;
        }
        const std::int64_t wall_hold_ms = now_ms - press_ms_;
        const std::int64_t recorded_ms =
            static_cast<std::int64_t>(full.size()) * 1000 / rate;
        const std::int64_t effective_hold_ms = std::max(wall_hold_ms, recorded_ms);
        if (effective_hold_ms < static_cast<std::int64_t>(settings.min_hold_ms)) {
            sink_.OnStatus("tap ignored: shorter than min_hold_ms");
            ClearCommandMode();
            FailToIdle(fsm_);
            return;
        }
    }

    const std::size_t chunks = chunk_count_.load(std::memory_order_relaxed);
    const double speech_ratio =
        chunks > 0 ? static_cast<double>(speech_chunk_count_.load(std::memory_order_relaxed)) /
                         static_cast<double>(chunks)
                   : 0.0;
    std::string raw;
    bool used_streaming = false;
    if (streamer_ && settings.streaming_stt && streamer_->CommittedCount() > 0) {
        std::vector<float> tail;
        {
            // R21-1: retire the silence marker and claim the tail under the
            // same lock the streaming commit uses, so a racing Tick cannot
            // commit another segment into audio the tail already covers.
            std::lock_guard<std::mutex> lock(commit_mutex_);
            silence_start_samples_.store(-1);
            tail = TakeTail();
        }
        if (settings.quiet_speech_boost && !tail.empty()) {
            tail = AudioGain::NormalizeLoudness(tail, true, speech_ratio);
        }
        std::string streamed;
        if (streamer_->Finish(tail, streamed)) {
            raw = streamed;
            used_streaming = true;
        }
    }
    if (!used_streaming && !cancel_requested_.load()) {
        std::vector<float> pcm = full;
        if (settings.quiet_speech_boost) {
            pcm = AudioGain::NormalizeLoudness(pcm, true, speech_ratio);
        }
        try {
            raw = stt_.Transcribe(pcm);
        } catch (const std::exception& e) {
            EmitError(ErrorCode::SttFailed, e.what());
            ClearCommandMode();
            FailToIdle(fsm_);
            return;
        }
    }

    if (cancel_requested_.load()) {
        sink_.OnStatus("cancelled during transcription, result discarded");
        ClearCommandMode();
        FailToIdle(fsm_);
        return;
    }

    // W03-1: apply the hallucination filter to the raw transcript before
    // the command-mode/pipeline branches, exactly as ab0493b wired it before
    // the ubuntu port (9fd9e5b) removed the call. A marker-only transcript
    // ("[BLANK_AUDIO]", "(music)", ...) is dropped to empty here so the
    // existing empty-transcript paths take over and nothing is injected.
    raw = WhisperText::FilterHallucinations(raw);

    if (CurrentState(fsm_) == State::TRANSCRIBING) {
        fsm_.TriggerEvent(Trigger::SST_COMPLETE);
    }

    if (in_command_mode_.load()) {
        // W03-1: a hallucination-only (or otherwise empty) instruction must
        // not reach the command LLM. ClearCommandMode() while the flag is
        // still set also drops the pending selection (clipboard restored)
        // like every other session exit.
        if (raw.empty()) {
            sink_.OnStatus("nothing to inject");
            ClearCommandMode();
            FailToIdle(fsm_);
            return;
        }
        in_command_mode_.store(false);
        if (command_ == nullptr) {
            FailToIdle(fsm_);
            return;
        }
        // W01-2: the command-mode budget comes from EngineSettings (clamped
        // to the schema range 500..60000) instead of the hardcoded 8000.
        // RV-FB N2: the cancel callback lets the controller drop the edit at
        // the last irreversible step (its own InjectText), while the engine
        // checkpoint below still owns the status/cleanup on this side.
        const CommandModeController::Result result = command_->Run(
            raw, ClampCommandTimeoutMs(settings.command_timeout_ms),
            [this]() { return cancel_requested_.load(); });
        // RV-FB N2 (post-fix review): a cancel posted while the command LLM
        // was editing (Escape / --trigger cancel) must not apply the edit
        // either - the same post-work checkpoint the transcription path got
        // in W01-1. ClearCommandMode() restores the user's clipboard, same
        // as every other command-session exit.
        if (cancel_requested_.load()) {
            sink_.OnStatus("cancelled during command, result discarded");
            ClearCommandMode();
            FailToIdle(fsm_);
            return;
        }
        if (!result.ok) {
            EmitError(result.code, result.error);
            FailToIdle(fsm_);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(text_mutex_);
            last_text_ = result.edited_text;
        }
        sink_.OnStatus("command applied");
        CompleteToIdle(fsm_);
        return;
    }

    const std::string final_text = pipeline_.Process(raw, settings.dictionary_fuzzy);

    if (cancel_requested_.load()) {
        sink_.OnStatus("cancelled during cleanup, result discarded");
        ClearCommandMode();
        FailToIdle(fsm_);
        return;
    }
    if (final_text.empty()) {
        sink_.OnStatus("nothing to inject");
        ClearCommandMode();
        FailToIdle(fsm_);
        return;
    }

    // P0-5 (audit H4): report the completed dictation before injection so
    // the transcript survives an injection failure (FR-10 no-silent-loss:
    // delivered text, saved text, or a stated reason - never nothing).
    {
        HistoryEntry entry;
        entry.timestamp = clock_.NowMs();
        entry.raw = raw;
        entry.text = final_text;
        entry.duration_ms =
            capture_start_ms_ > 0 ? clock_.NowMs() - capture_start_ms_ : 0;
        // W03-4: debug transcript logging, finally wired. Same text that is
        // reported to the sink; Log::Transcript itself is double-gated (the
        // Log singleton's own opt-in + Debug level), so the engine flag
        // alone can never leak a transcript into lwf.log.
        if (settings.debug_log_transcripts) {
            lwf::Log::Transcript(final_text);
        }
        sink_.OnDictationResult(entry);
    }

    try {
        injector_.InjectText(final_text);
    } catch (const InjectionException& e) {
        EmitError(e.Code(), e.what());
        FailToIdle(fsm_);
        return;
    } catch (const std::exception& e) {
        EmitError(ErrorCode::InjectFailed, e.what());
        FailToIdle(fsm_);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(text_mutex_);
        last_text_ = final_text;
    }
    // P2-4 (FR-14): the delivery outcome is a structured signal, not a
    // status string to parse - the daemon's counters ride on it.
    sink_.OnDictationInjected();
    sink_.OnStatus("injected: text ready");
    CompleteToIdle(fsm_);
}

void DictationEngine::DiscardCapture(const char* reason) {
    // R01-4: the session is over - a stale hands-free flag would auto-end a
    // later push-to-talk session.
    SetHandsFree(false);
    // R01-2: a stale command-mode flag would hijack the NEXT dictation into
    // an LLM edit; drop the pending selection like HandleCancel does.
    ClearCommandMode();
    RequestCancel();
    try {
        capture_.Stop();
    } catch (const std::exception& e) {
        lwf::Log::Debug(std::string("capture stop during discard failed: ") + e.what());
    }
    const State state = CurrentState(fsm_);
    if (state == State::CAPTURING) {
        fsm_.TriggerEvent(Trigger::TIMEOUT);
        FailToIdle(fsm_);
    } else if (state == State::ARMED) {
        fsm_.TriggerEvent(Trigger::HOTKEY_RELEASE);
    } else if (state == State::TRANSCRIBING) {
        fsm_.TriggerEvent(Trigger::TIMEOUT);
    } else if (state == State::POSTPROCESSING) {
        fsm_.TriggerEvent(Trigger::TIMEOUT);
        FailToIdle(fsm_);
    }
    sink_.OnStatus(std::string("dictation discarded: ") + reason);
}

void DictationEngine::HandlePasteLast() {
    std::string text;
    {
        std::lock_guard<std::mutex> lock(text_mutex_);
        text = last_text_;
    }
    if (text.empty()) {
        sink_.OnStatus("nothing to paste");
        return;
    }
    try {
        injector_.InjectText(text);
        sink_.OnStatus("pasted last transcript");
    } catch (const std::exception& e) {
        sink_.OnError(ErrorCode::InjectFailed, e.what());
    }
}

void DictationEngine::HandleCancel() {
    const State state = CurrentState(fsm_);
    if (state == State::IDLE || state == State::EMITTING) {
        return;
    }
    // R01-4: cancel ends the session - drop hands-free or a later
    // push-to-talk session is auto-ended by the stale flag.
    SetHandsFree(false);
    if (in_command_mode_.exchange(false) && command_ != nullptr) {
        command_->CancelPending();
    }
    RequestCancel();
    try {
        capture_.Stop();
    } catch (const std::exception& e) {
        lwf::Log::Debug(std::string("capture stop during discard failed: ") + e.what());
    }
    if (state == State::ARMED || state == State::CAPTURING || state == State::TRANSCRIBING) {
        fsm_.TriggerEvent(Trigger::CANCEL);
    }
    sink_.OnStatus("cancelled");
}

void DictationEngine::HandleMicLost() {
    // R01-2: the session is over - a stale command-mode flag would hijack the
    // NEXT dictation into an LLM edit. R01-4: same for hands-free.
    SetHandsFree(false);
    ClearCommandMode();
    RequestCancel();
    try {
        capture_.Stop();
    } catch (const std::exception& e) {
        lwf::Log::Debug(std::string("capture stop after mic loss failed: ") + e.what());
    }
    const State state = CurrentState(fsm_);
    if (state == State::ARMED || state == State::CAPTURING || state == State::TRANSCRIBING) {
        fsm_.TriggerEvent(Trigger::CANCEL);
    }
    EmitError(ErrorCode::MicLost, "microphone was lost or unplugged mid-dictation");
    sink_.OnStatus("dictation discarded: microphone lost");
}

void DictationEngine::Tick() {
    const std::int64_t now = clock_.NowMs();
    const State state = CurrentState(fsm_);
    if (!IsCapturingLike(state)) {
        return;
    }
    if (capture_.DeviceLost()) {
        HandleMicLost();
        return;
    }
    const EngineSettings settings = SettingsSnapshot();
    const bool hands_free = hands_free_.load();
    const bool speech = speech_started_.load();
    if (state == State::CAPTURING) {
        MaybeCommitStreamingSegment();
        if (hands_free && settings.hands_free_silence_ms > 0 && speech &&
            now - last_speech_ms_.load(std::memory_order_relaxed) >=
                settings.hands_free_silence_ms) {
            SetHandsFree(false);
            StopAndTranscribe(now, false);
            return;
        }
        if (now - capture_start_ms_ >= settings.max_recording_ms) {
            StopAndTranscribe(now, true);
            return;
        }
    } else if (state == State::ARMED) {
        if (now - capture_start_ms_ >= settings.max_recording_ms) {
            // R01-1: a bare TIMEOUT trigger left the mic hot and the
            // recording growing forever. DiscardCapture() stops the capture
            // device (and clears hands-free / command mode like every other
            // session exit) before returning to IDLE.
            DiscardCapture("no speech detected");
        }
    }
}

void DictationEngine::ClearCommandMode() {
    // Mirrors HandleCancel's exit: drop the flag and the pending selection so
    // an abandoned command-mode session cannot hijack the NEXT dictation.
    if (in_command_mode_.exchange(false) && command_ != nullptr) {
        command_->CancelPending();
    }
}
