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
#include <stdexcept>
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

// Issue #47: the pre-roll is active only when it is both enabled AND has a
// non-zero window (preroll_ms == 0 disables the ring). The engine's rolling
// mode - the mic staying open between dictations - follows the same verdict
// so a zero window never holds the mic open for nothing.
bool PreRollActive(const EngineSettings& settings) {
    return settings.preroll_enabled && ClampPrerollMs(settings.preroll_ms) > 0;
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
      streamer_(std::make_unique<StreamingDictator>(
          stt, [this](const std::string& text) { EmitPartialTranscript(text); })) {
    // Issue #31: the RT->worker transport. The capture's ring is preallocated
    // for this engine's max_recording window (plus margin) so a worker stall
    // the length of a maximum session cannot drop audio; the engine is
    // constructed before any Start()/BeginRolling(), so the (possible) ring
    // build inside the capture cannot race a live audio callback. The
    // drain scratch (one VAD window) is allocated once here - the drain path
    // never allocates per chunk either. (#52 note: the streamer keeps its
    // partial-transcript callback; the capture's chunk-sink registration is
    // gone with the #31 transport - the worker drains the ring instead.)
    capture_.ReserveAudioTransportMs(settings_.max_recording_ms);
    drain_scratch_.assign(kVadWindowSamples, 0.0f);
    // Issue #47: the pre-roll ring exists from construction when the
    // feature is on, so the very first dictation already carries its
    // pre-press audio (the rolling capture itself opens on the first Tick
    // at IDLE - or at the first press if that lands earlier).
    RebuildPreRollRing(settings_);
    // Issue #50: the DSP stage is configured from the same startup snapshot
    // so the between-session pre-roll feed is processed from the very first
    // rolling chunk too (noise-floor learning starts immediately); every
    // BeginCapture re-applies the per-session snapshot below. Construction
    // happens before any worker or audio callback exists, so this is the
    // one Configure that cannot race anything.
    dsp_.Configure(settings_.noise_suppression_enabled,
                   ClampNoiseStrength(settings_.noise_suppression_strength),
                   settings_.agc_enabled);
    dsp_active_.store(settings_.noise_suppression_enabled || settings_.agc_enabled,
                     std::memory_order_relaxed);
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
    worker_ = std::thread([this] { Run(); });
}

void DictationEngine::Stop() {
    running_.store(false);
    queue_.Close();
    // Issue #103: cancel any in-flight transcription before joining so
    // shutdown finishes promptly instead of blocking behind a long STT call
    // (past systemd's TimeoutStopSec=5 on Linux; same Stop() on Windows).
    RequestCancel();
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
// a dying engine must not leave the capture device hot - miniaudio would
// keep pushing frames into a dead engine's transport ring. Best effort and
// idempotent, so Stop()-dtor-Stop and destruction while ARMED/CAPTURING are
// all safe. The capture stops while this engine still owns the ring's
// consumer side, so once this returns no audio callback can write another
// frame.
void DictationEngine::TeardownCapture() {
    // Issue #53: a dying engine must not keep failed dictation audio in
    // memory - the last-recording holder is cleared on every shutdown path
    // (Stop() and the worker's Quit teardown share this seam). Silent by
    // design: the sink may already be tearing down alongside, and the
    // read accessor (RetryAvailable) still reports the cleared state.
    {
        std::lock_guard<std::mutex> lock(retry_mutex_);
        retry_pcm_.clear();
    }
    try {
        capture_.Stop();
    } catch (const std::exception& e) {
        lwf::Log::Debug(std::string("capture stop during engine shutdown failed: ") + e.what());
    }
    // Issue #47: the engine is down - no session is open and no rolling
    // capture may outlive it. The capture-side Stop above already closed
    // the mic; these flags are what the drain path would have consulted, so
    // a late drained chunk (a capture still draining) finds the closed path
    // and feeds nothing.
    session_capture_open_.store(false, std::memory_order_release);
    rolling_open_ = false;
    // Issue #50: the device is stopped, so this is the safe point to reset
    // the DSP stage's streaming pipe - the held-back tail of whatever the
    // engine heard last must not surface as stale head audio if the engine
    // restarts on a re-rolled capture. The noise-floor estimate is kept
    // like at every other reset (the stage is per-engine, not per-process).
    if (dsp_active_.load(std::memory_order_relaxed)) {
        dsp_.ResetPipe();
    }
}

void DictationEngine::Run() {
    while (running_.load()) {
        // Issue #31: the drain rides the head of every worker turn, BEFORE
        // any queued event is handled, so audio that arrived while the loop
        // was blocked in PopFor is always processed before the next hotkey
        // event observes engine state (the pre-fix ordering: the audio
        // thread processed a chunk the instant it arrived).
        DrainCaptureAudio();
        std::optional<EngineEvent> event = queue_.PopFor(20);
        if (event) {
            HandleEvent(*event);
            if (event->type == EngineEventType::Quit) {
                // N-5: an in-band Quit is a shutdown like Stop() - leave the
                // same stopped state (not running, queue closed, capture
                // stopped, in that order so no audio callback can race the
                // teardown) instead of silently dying with running_ still
                // true, a possibly hot mic and a dead loop. Joining this
                // thread stays with Start()/Stop(), which also keeps Start()
                // after Quit a defined restart.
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
    // Issue #31: same ordering rule as Run(): the drain runs before the
    // queued event is handled, so a caller-driven turn (the deterministic
    // test drive, and any synchronous waiter) sees the audio that arrived
    // before the event was posted.
    DrainCaptureAudio();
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
    // for, so dropping it would LOSE an action, not protect one. Retry is
    // deliberately NOT marked either (#53): same reasoning - it touches no
    // session state, and the clip it re-transcribes is consistent whenever
    // the event drains. Cancel and Quit must never be dropped (Quit is the
    // shutdown path; a Cancel racing a busy window still cancels the
    // in-flight session from the posting thread via RequestCancel).
    if (IsBusyFinishing(fsm_.CurrentState())) {
        switch (type) {
            case EngineEventType::PttPress:
                event.queued_while_busy = true;
                // The text status is useful in logs but may not be visible
                // while the user is holding a global hotkey in another app.
                // A short, distinct cue makes the ignored press immediate
                // and discoverable. TonePlayer::Play is thread-safe and
                // non-blocking, so this is safe from the hotkey polling thread.
                sink_.OnStatus("busy during transcription, press ignored");
                if (SettingsSnapshot().sound_enabled) {
                    PlayTone(ToneGenerator::BusyTone());
                }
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

// Issue #31: the worker-side drain of the capture's transport ring. This is
// the single consumer of the ring (the SPSC contract), so every drain is
// serialized through drain_mutex_ - the worker's Run()/Tick() drains and a
// caller-driven ProcessOne() drain (which can run concurrently when a
// caller drives a started engine) never overlap. Each Read pops at most
// one VAD window's worth of samples into the preallocated scratch and hands
// it to ProcessAudioChunk, so the per-chunk granularity the rest of the
// engine reasons about (windows, markers, anchors) survives the transport.
void DictationEngine::DrainCaptureAudio() {
    const std::lock_guard<std::mutex> lock(drain_mutex_);
    for (;;) {
        const std::size_t n =
            capture_.DrainAudio(drain_scratch_.data(), drain_scratch_.size());
        if (n == 0) {
            break;
        }
        ProcessAudioChunk(drain_scratch_.data(), n);
    }
    // Issue #31: surfacing the drop counter - a non-zero delta means the
    // real-time side found the ring full, i.e. this drain cadence fell
    // behind, and frames were lost. One log line per observed stall batch.
    const std::uint64_t dropped = capture_.DroppedAudioFrames();
    if (dropped != dropped_audio_last_) {
        dropped_audio_last_ = dropped;
        lwf::Log::Warning("audio transport dropped " + std::to_string(dropped) +
                          " frame(s): the worker fell behind the capture");
    }
}

// Issue #31: the worker-side body of the old audio-callback chunk path
// (DictationEngine::OnAudioChunk) - verbatim semantics, executed on the
// drain thread instead of the real-time audio thread: peak/level, pre-roll
// routing, session energy, session accumulation (now the ENGINE owns the
// recording for every session - the capture only transports), tone-window
// skip, VAD window scoring (the ONNX provider call), span anchors, silence
// markers and FSM speech triggers. Called only from DrainCaptureAudio.
void DictationEngine::ProcessAudioChunk(const float* samples, std::size_t frame_count) {
    // Issue #50: the optional local DSP stage (noise suppression + AGC)
    // runs FIRST, before every consumer below - the level meter, the
    // between-session pre-roll ring feed, the session_pcm_ accumulation,
    // the #33 tone-window budget and the #51/#140 VAD energy scoring - so the
    // VAD and every STT-bound buffer hear the processed stream. The stage
    // never changes the sample count per call (beyond the bounded emission
    // lag documented in src/audio/Dsp.h), so all sample-count arithmetic
    // below stays valid on the processed stream: with the DSP off this
    // function's behavior is bit-identical to the pre-#50 engine.
    //
    // Both the level meter and the #140 calibrated quiet-speech RMS evidence
    // deliberately observe the PROCESSED stream: with AGC on, low-level voice
    // may rise above the rescue floor; with suppression on, background noise
    // is reduced before the consecutive-window gate. The onboarding mic
    // preview keeps observing raw device level through its own capture.
    //
    // #31 interplay (resolved at merge, per the recorded plan): the DSP stage
    // re-homed with the chunk to this worker drain point - it is a
    // self-contained callable with preallocated buffers and no locks, so the
    // move kept it unchanged. bench/lwf_dsp_bench pins the per-call cost.
    const float* feed = samples;
    std::size_t feed_count = frame_count;
    if (frame_count > 0 && dsp_active_.load(std::memory_order_relaxed)) {
        const auto processed = dsp_.Process(samples, frame_count);
        feed = processed.first;
        feed_count = processed.second;
        if (feed_count == 0) {
            // Suppressor warm-up: the chunk's whole emission is still held
            // back (the first frame of a stream is not complete yet). Nothing
            // was delivered, so there is nothing to meter, ring, accumulate
            // or score - and the held-back samples reappear in later calls
            // (or the session-end flush).
            return;
        }
    }
    float peak = 0.0f;
    for (std::size_t i = 0; i < feed_count; ++i) {
        peak = std::max(peak, std::fabs(feed[i]));
    }
    audio_level_.store(peak, std::memory_order_relaxed);
    // Issue #47: chunks that arrive outside an open session are pre-roll
    // input. While the pre-roll keeps the mic open between dictations these
    // are the between-session chunks: they feed the in-memory ring (bounded
    // by preroll_ms, never VAD-scored, never written to disk) and become the
    // next session's prepended audio. With the pre-roll off the capture is
    // stopped between sessions, so this only fires mid-teardown - dropping
    // is today's behavior.
    if (!session_capture_open_.load(std::memory_order_acquire)) {
        FeedPreRoll(feed, feed_count);
        return;
    }
    // #140: quiet-speech evidence is decided from sustained, calibrated
    // VAD-negative sample windows in ScoreVadWindows(), not from one chunk's
    // peak. This remains gated on an open session so between-session pre-roll
    // noise cannot contribute.
    const State state = CurrentState(fsm_);
    if (state != State::ARMED && state != State::CAPTURING) {
        return;
    }
    // Issue #50 (re-homed with #31): with the DSP on this accumulation
    // stores the PROCESSED stream - the capture's ring (the raw device
    // stream) is only a transport and never reaches STT, so the engine-owned
    // session buffer is the session's single STT source in every mode.
    // Issue #31/#47: the engine owns the session audio for EVERY session -
    // classic ones included (the capture streams without recording; the
    // transport ring replaced its recording_). One flat critical section,
    // never nested with commit_mutex_: the worker reads this buffer under
    // commit_mutex_ via SessionRecording(), so the lock order is
    // commit_mutex_ -> session_pcm_mutex_ everywhere. The buffer is
    // reserved for the whole max_recording window at BeginCapture, so this
    // insert never grows memory in the steady state.
    {
        std::lock_guard<std::mutex> lock(session_pcm_mutex_);
        session_pcm_.insert(session_pcm_.end(), feed, feed + feed_count);
    }
    const std::int64_t before = total_samples_.fetch_add(static_cast<std::int64_t>(feed_count));
    bool speech = true;
    // Issue #51: the speech windows this call scores, in raw sample space,
    // merged into the session span under commit_mutex_ below so the pair
    // can never tear against the streaming commit's reads.
    SpeechSpan chunk_span;
    if (vad_ == nullptr) {
        // Issue #22: without a VAD there are no provider windows, but the
        // quiet-speech ratio still needs one unit on both sides - count
        // the reassembled 512-sample windows with the same shared amplitude
        // floor, so quiet speech that carries
        // energy earns the boost and silence does not. The FSM semantics of
        // this branch are untouched: every callback still counts as speech
        // (arming, silence markers, timeouts).
        CountAmplitudeWindows(feed, feed_count, before, chunk_span);
        if (state == State::ARMED) {
            speech_started_.store(true);
            fsm_.TriggerEvent(Trigger::VAD_SPEECH);
        }
        last_speech_ms_.store(clock_.NowMs(), std::memory_order_relaxed);
    } else {
        // IB-33 (#33): the first tone-window samples of the session are the
        // captured start tone (it plays while the capture is already open),
        // so they are dropped before any VAD scoring - without this the beep
        // could trip onset detection on open speakers. The budget is consumed
        // atomically and clamped to the chunk; sample bookkeeping above
        // (total_samples_/silence markers) stays in raw recorded space, which
        // is what the streaming offsets index into.
        std::size_t scored = feed_count;
        const std::int64_t skip = tone_skip_samples_.load(std::memory_order_relaxed);
        if (skip > 0) {
            const std::int64_t claimed = tone_skip_samples_.fetch_sub(
                static_cast<std::int64_t>(feed_count), std::memory_order_relaxed);
            if (claimed > 0) {
                const std::int64_t drop =
                    std::min(claimed, static_cast<std::int64_t>(feed_count));
                scored = feed_count - static_cast<std::size_t>(drop);
            }
        }
        if (scored > 0) {
            // Issue #51: the raw index of the first scored sample (chunk
            // start plus the skipped head) rides along so the windows popped
            // below know their raw positions.
            speech = ScoreVadWindows(feed + (feed_count - scored), scored,
                                     state == State::ARMED,
                                     before + static_cast<std::int64_t>(feed_count - scored),
                                     chunk_span);
        }
        // scored==0 keeps speech=true: onset still needs real VAD speech (no-VAD mirror).
    }
    {
        // R21-1: the silence marker writes must not interleave with the
        // streaming commit's check-then-act (see MaybeCommitStreamingSegment).
        std::lock_guard<std::mutex> lock(commit_mutex_);
        if (speech) {
            speech_seen_.store(true);
            silence_start_samples_.store(-1);
            // Issue #51: fold this call's speech-window observations into
            // the session span. Windows pop in chronological order, so the
            // first speech window of the call sets the span head exactly
            // once, and later ones extend the span end monotonically.
            if (chunk_span.first_speech_sample >= 0 &&
                first_speech_sample_.load(std::memory_order_relaxed) < 0) {
                first_speech_sample_.store(chunk_span.first_speech_sample,
                                           std::memory_order_relaxed);
            }
            if (chunk_span.last_speech_end_sample >
                last_speech_end_sample_.load(std::memory_order_relaxed)) {
                last_speech_end_sample_.store(chunk_span.last_speech_end_sample,
                                              std::memory_order_relaxed);
            }
        } else if (speech_seen_.load() && silence_start_samples_.load() == -1) {
            silence_start_samples_.store(before);
        }
    }
}

void DictationEngine::StageVadSamples(const float* samples, std::size_t frame_count,
                                       std::int64_t raw_base) {
    std::lock_guard<std::mutex> lock(vad_mutex_);
    // Issue #51: an empty leftover has no position; the first staged sample
    // of this call re-anchors the buffer in raw recorded space.
    if (vad_leftover_.empty()) {
        vad_leftover_start_ = raw_base;
    }
    vad_leftover_.insert(vad_leftover_.end(), samples, samples + frame_count);
}

bool DictationEngine::PopVadWindow(std::vector<float>& window, std::int64_t& raw_start) {
    std::lock_guard<std::mutex> lock(vad_mutex_);
    if (vad_leftover_.size() < kVadWindowSamples) {
        return false;
    }
    window.assign(vad_leftover_.begin(), vad_leftover_.begin() + kVadWindowSamples);
    vad_leftover_.erase(vad_leftover_.begin(), vad_leftover_.begin() + kVadWindowSamples);
    // Issue #51: report the popped window's raw position before advancing
    // the anchor (the next window starts exactly kVadWindowSamples later).
    raw_start = vad_leftover_start_;
    vad_leftover_start_ += static_cast<std::int64_t>(kVadWindowSamples);
    return true;
}

void DictationEngine::CountAmplitudeWindows(const float* samples, std::size_t frame_count,
                                            std::int64_t raw_base, SpeechSpan& observed_span) {
    // Issue #22: the null-VAD counterpart of ScoreVadWindows - same 512-
    // sample reassembly, classification via kVadAmplitudeFloor instead of
    // a provider. Both counters stay in window units, so the ratio is
    // identical in shape to the VAD session's.
    StageVadSamples(samples, frame_count, raw_base);
    std::vector<float> window;
    std::int64_t window_start = 0;
    while (PopVadWindow(window, window_start)) {
        vad_window_count_.fetch_add(1, std::memory_order_relaxed);
        bool window_speech = false;
        for (const float sample : window) {
            if (sample > kVadAmplitudeFloor || sample < -kVadAmplitudeFloor) {
                window_speech = true;
                break;
            }
        }
        if (window_speech) {
            speech_window_count_.fetch_add(1, std::memory_order_relaxed);
            // Issue #51: same span tracking as ScoreVadWindows below, so the
            // trim does not care which path classified the windows.
            if (observed_span.first_speech_sample < 0) {
                observed_span.first_speech_sample = window_start;
            }
            observed_span.last_speech_end_sample =
                window_start + static_cast<std::int64_t>(kVadWindowSamples);
        }
    }
}

bool DictationEngine::ScoreVadWindows(const float* samples, std::size_t frame_count, bool armed,
                                       std::int64_t raw_base, SpeechSpan& observed_span) {
    StageVadSamples(samples, frame_count, raw_base);
    bool speech = false;
    bool still_armed = armed;
    std::vector<float> window;
    std::int64_t window_start = 0;
    while (PopVadWindow(window, window_start)) {
        // Issue #22: every window consumed here enters the ratio's
        // denominator, so numerator and denominator share one unit (512-
        // sample windows) no matter how the device chunks its callbacks.
        // A provider-throw window is scored as silence below and still
        // counts - it was consumed and classified.
        vad_window_count_.fetch_add(1, std::memory_order_relaxed);
        bool window_speech = false;
        bool provider_ok = true;
        try {
            window_speech = vad_->IsSpeech(window);
        } catch (const std::exception&) {
            // R06-2/R20-1: a provider error must never escape the audio
            // callback (std::terminate through the C boundary). Score the
            // window as silence and keep capturing, but do not let a failed
            // provider fall through into the quiet-speech rescue path.
            window_speech = false;
            provider_ok = false;
        }
        if (!provider_ok) {
            quiet_energy_samples_ = 0;
            continue;
        }
        if (!window_speech) {
            // #140: only a sustained run of windows with meaningful RMS
            // energy may rescue a VAD-negative recording. This is a
            // conservative low-voice fallback, not a generic "any sound"
            // detector: isolated clicks, keyboard noise and low-level room
            // ambience do not accumulate enough qualifying sample time.
            if (HasCalibratedQuietSpeechEnergy(window)) {
                quiet_energy_samples_ += static_cast<std::int64_t>(window.size());
                int sample_rate = capture_.SampleRate();
                if (sample_rate <= 0) {
                    sample_rate = 16000;
                }
                const std::int64_t required_samples =
                    (static_cast<std::int64_t>(sample_rate) *
                         kQuietSpeechMinimumDurationMs +
                     999) /
                    1000;
                if (quiet_energy_samples_ >= required_samples) {
                    audio_energy_.store(true, std::memory_order_relaxed);
                }
            } else {
                quiet_energy_samples_ = 0;
            }
            continue;
        }
        quiet_energy_samples_ = 0;
        speech = true;
        speech_window_count_.fetch_add(1, std::memory_order_relaxed);
        last_speech_ms_.store(clock_.NowMs(), std::memory_order_relaxed);
        // Issue #51: windows pop in chronological order, so the first
        // speech window sets the observed span's head and later ones extend
        // its end; ProcessAudioChunk merges this into the session span.
        if (observed_span.first_speech_sample < 0) {
            observed_span.first_speech_sample = window_start;
        }
        observed_span.last_speech_end_sample =
            window_start + static_cast<std::int64_t>(kVadWindowSamples);
        if (still_armed) {
            still_armed = false;
            speech_started_.store(true);
            fsm_.TriggerEvent(Trigger::VAD_SPEECH);
        }
    }
    return speech;
}

double DictationEngine::SpeechWindowRatio() const {
    // Issue #22: numerator and denominator must count the same unit - the
    // 512-sample VAD windows actually scored. The old ratio divided speech
    // windows by device callbacks, so with 160-frame callbacks (the usual
    // 10 ms period at 16 kHz) it could never exceed 160/512 ~= 0.31 and the
    // 0.15 boost threshold needed roughly 48% real speech, while without a
    // VAD it stayed 0 and the boost never applied. No window scored yet ->
    // 0.0, which NormalizeLoudness treats as "do not touch".
    const std::size_t windows = vad_window_count_.load(std::memory_order_relaxed);
    if (windows == 0) {
        return 0.0;
    }
    return static_cast<double>(speech_window_count_.load(std::memory_order_relaxed)) /
           static_cast<double>(windows);
}

float DictationEngine::AudioLevel() const noexcept {
    return audio_level_.load(std::memory_order_relaxed);
}

void DictationEngine::SetHandsFree(bool enabled) {
    hands_free_.store(enabled);
}

bool DictationEngine::HandsFree() const noexcept {
    return hands_free_.load(std::memory_order_relaxed);
}

void DictationEngine::SetCommandController(CommandModeController* controller) {
    command_ = controller;
}

void DictationEngine::SetToneFeedback(IToneFeedback* tones) {
    tones_ = tones;
}

void DictationEngine::SetSettings(const EngineSettings& settings) {
    bool paused_now = false;
    bool preroll_changed = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        // Issue #19: only the enabled->disabled edge needs action; a re-run
        // of the same snapshot (or a re-enable) must not re-cancel anything.
        paused_now = settings_.dictation_enabled && !settings.dictation_enabled;
        // Issue #47: only the pre-roll keys need the ring rebuilt; a re-run
        // of the same snapshot must not drop the collected pre-press audio.
        preroll_changed = settings_.preroll_enabled != settings.preroll_enabled ||
                          settings_.preroll_ms != settings.preroll_ms;
        settings_ = settings;
    }
    if (paused_now) {
        CancelPausedSession();
    }
    if (preroll_changed) {
        // Issue #47: the ring follows the new window immediately (contents
        // dropped - the pre-roll restarts empty, bounded memory). The rolling
        // capture open/close is Tick's business at IDLE, and the session-end
        // step consults the new settings when a session is still running.
        RebuildPreRollRing(settings);
    }
}

void DictationEngine::SetDictationEnabled(bool enabled) {
    bool paused_now = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        paused_now = settings_.dictation_enabled && !enabled;
        settings_.dictation_enabled = enabled;
    }
    if (paused_now) {
        CancelPausedSession();
    }
}

void DictationEngine::SetMicDevice(const std::string& device_name) {
    // #48 (mic picker): only STORE the requested device here - the switch is
    // applied at the next BeginCapture (ApplyPendingMicDevice), the single
    // between-sessions point where the capture is guaranteed stopped. The
    // daemon's reload block calls this from its main thread while the worker
    // may be mid-session; the mutex keeps the pending value race-free.
    const std::lock_guard<std::mutex> lock(mic_device_mutex_);
    pending_mic_device_ = device_name;
    mic_device_pending_ = true;
}

void DictationEngine::ApplyPendingMicDevice() {
    std::string requested;
    {
        const std::lock_guard<std::mutex> lock(mic_device_mutex_);
        if (!mic_device_pending_) {
            return;
        }
        mic_device_pending_ = false;
        requested = pending_mic_device_;
    }
    bool switched = false;
    // #48 + #47 reconciliation: the switch routes through Reinitialize(),
    // whose contract requires the device NOT to be running. With the pre-roll
    // active the capture keeps ROLLING between sessions, so a pending mic
    // switch would otherwise re-init a live device (the audio-callback race
    // the contract exists to avoid). Close the rolling device first - the
    // next BeginCapture re-opens it (BeginRolling() when a session opens, and
    // ManageRollingCapture re-arms it between sessions after this switch).
    if (rolling_open_) {
        try {
            capture_.Stop();
            rolling_open_ = false;
            rolling_retry_after_ms_ = 0;
        } catch (const std::exception& e) {
            lwf::Log::Debug(std::string("capture stop before mic switch failed: ") +
                            e.what());
        }
    }
    try {
        // MiniaudioCapture::SetDeviceName routes through Reinitialize(); a
        // capture without the switch seam (the light build's null capture,
        // IAudioCapture's default) returns false and keeps its device - the
        // dictation then starts on the current capture, exactly as before.
        switched = capture_.SetDeviceName(requested);
    } catch (const std::exception& e) {
        // A throwing switch must never take the session down with it: the
        // Start() below still runs on whatever device the capture holds.
        lwf::Log::Warning(std::string("mic switch to '") + requested +
                          "' failed: " + e.what() + " - the session starts on the current "
                          "device");
    }
    if (switched) {
        lwf::Log::Info("capture re-opened on mic_device '" +
                       (requested.empty() ? std::string("(session default)") : requested) +
                       "'");
    } else {
        lwf::Log::Warning("mic_device '" + requested + "' was not applied - this capture "
                          "does not support live switching (light build?)");
    }
}

void DictationEngine::SetVadThreshold(float threshold) {
    // Issue #49: the calibration write path (the daemon's SIGHUP reload after
    // `calibrate` or a manual vad_threshold edit) pushes the live value into
    // the provider. vad_ is fixed at construction and the provider's
    // SetThreshold serializes against the drain thread's IsSpeech() window
    // scoring, so this is safe to call while a session is capturing.
    if (vad_ != nullptr) {
        vad_->SetThreshold(threshold);
    }
}

void DictationEngine::CancelPausedSession() {
    // Issue #19: a pause landing while a session is active behaves exactly
    // like the cancel hotkey - PostEvent(Cancel) flips cancel_requested_
    // immediately (W01-1) so any in-flight StopAndTranscribe discards its
    // result, and the queued event performs the state cleanup on the worker
    // thread (discard, no injection, "cancelled" notice). With no session
    // active, HandleCancel is a no-op on IDLE.
    PostEvent(EngineEventType::Cancel);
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

void DictationEngine::EmitPartialTranscript(const std::string& text) {
    // Issue #52 (live partial transcript): runs on the StreamingDictator
    // worker thread, inside the streamer's locked notification region - see
    // StreamingDictation.cpp for why that lock is the ordering guarantee
    // against Cancel()/Begin(). Latch BEFORE the sink call so any sink that
    // observes the partial is guaranteed to have the clear callback armed.
    partial_live_.store(true, std::memory_order_relaxed);
    sink_.OnPartialTranscript(text);
}

void DictationEngine::ClearPartialTranscript() {
    // Issue #52: cancel / session end clears the live partial line with an
    // empty-text callback. Gated on partial_live_ so a session that never
    // surfaced a partial (streaming off, one-shot path) emits nothing: the
    // partial surface stays transcript-only, and sinks that do not render
    // it see no extra chatter.
    if (partial_live_.exchange(false, std::memory_order_relaxed)) {
        sink_.OnPartialTranscript("");
    }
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
        // with the drain thread's marker updates (ProcessAudioChunk) and the tail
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
        const std::vector<float> all = SessionRecording();
        if (silence_start > static_cast<std::int64_t>(all.size())) {
            return;
        }
        std::int64_t head = committed;
        std::int64_t segment_end = silence_start;
        if (committed == 0) {
            // IB-33 (#33) + Issue #51: the first committed segment originates
            // at the session head (sample 0), so it is the slice that drops
            // the captured start tone's window and - when silence trimming is
            // on - the leading silence up to the speech span's padded head
            // (plus the segment's own trailing pause beyond the pad). Later
            // segments and the tail start past a committed offset that
            // already spans the window, so the tone trim never touches them;
            // interior segments are deliberately also left alone by the
            // silence trim - their heads are pause boundaries the commit
            // logic already cut at, and the session-global span only
            // describes the first and last speech. Offsets stay in raw
            // recorded space (committed_samples_ below still advances to
            // silence_start); only the STT-bound content is trimmed.
            const SpeechSpan span = SpeechSpanSnapshot();
            const auto range = SttBoundRange(0, silence_start, span, settings);
            head = range.first;
            segment_end = range.second;
        }
        segment.assign(all.begin() + static_cast<std::ptrdiff_t>(head),
                       all.begin() + static_cast<std::ptrdiff_t>(segment_end));
        if (committed == 0) {
            // Issue #47: the first segment originates at the session head, so
            // like the one-shot path it carries the pre-roll snapshot ahead
            // of the trimmed recording slice - the words spoken before
            // the press survive in streaming mode too. The slice math above
            // stays in recorded space; only the STT-bound content gains the
            // prepended audio.
            segment = PrependPreRoll(std::move(segment));
        }
        committed_samples_.store(silence_start);
        silence_start_samples_.store(-1);
    }
    if (settings.quiet_speech_boost && !segment.empty()) {
        // Issue #22: window-unit speech ratio; SpeechWindowRatio() is shared
        // with the StopAndTranscribe tail so the two call sites cannot drift
        // apart again.
        segment = AudioGain::NormalizeLoudness(segment, true, SpeechWindowRatio());
    }
    streamer_->CommitSegment(std::move(segment));
}

std::vector<float> DictationEngine::TakeTail(const EngineSettings& settings) {
    // Caller must hold commit_mutex_ so the committed offset read, the span
    // snapshot and the recording claim stay atomic against streaming
    // commits and the drain thread's span merges.
    const std::vector<float> all = SessionRecording();
    const std::int64_t committed = committed_samples_.load();
    if (committed >= static_cast<std::int64_t>(all.size())) {
        return {};
    }
    // IB-33 (#33): a tail that originates at the session head (the degenerate
    // case where nothing was committed) is a head slice and must drop the
    // tone window like the one-shot path. Issue #51: the tail is the LAST
    // streaming segment, so when trimming is on its trailing silence - the
    // release hangover's quiet tail past the speech span plus the pad - is
    // cut here (speech tail frames inside the span or the pad are kept).
    const SpeechSpan span = SpeechSpanSnapshot();
    const auto range = SttBoundRange(committed > 0 ? committed : 0,
                                     static_cast<std::int64_t>(all.size()), span, settings);
    if (committed <= 0) {
        // Issue #47: the head-origin tail is also the only tail that can carry
        // the pre-roll - everything past a committed offset was already
        // transcribed with it in the first segment.
        return PrependPreRoll(SlicePcm(all, range.first, range.second));
    }
    return SlicePcm(all, range.first, range.second);
}

std::int64_t DictationEngine::ToneWindowSamples(const EngineSettings& settings) const {
    // IB-33 (#33): only mask a window when the start tone actually plays at
    // BeginCapture - the same condition PlayTone() itself acts on (sound
    // enabled in the settings snapshot and a tone feedback attached). With
    // no tone feedback there is no beep in the recording, and trimming would
    // eat the user's first real samples instead.
    if (!settings.sound_enabled || tones_ == nullptr) {
        return 0;
    }
    int rate = capture_.SampleRate();
    if (rate <= 0) {
        rate = 16000;
    }
    const std::int64_t duration_ms = ToneGenerator::StartTone().duration_ms;
    return duration_ms * rate / 1000;
}

SpeechSpan DictationEngine::SpeechSpanSnapshot() const {
    // Issue #51: plain atomic loads; the pair is consistent wherever the
    // drain thread is known quiet (after capture_.Stop()) or under
    // commit_mutex_, which serializes its span merges (see ProcessAudioChunk).
    SpeechSpan span;
    span.first_speech_sample = first_speech_sample_.load(std::memory_order_relaxed);
    span.last_speech_end_sample = last_speech_end_sample_.load(std::memory_order_relaxed);
    return span;
}

std::pair<std::int64_t, std::int64_t> DictationEngine::SttBoundRange(
    std::int64_t begin, std::int64_t end, const SpeechSpan& span,
    const EngineSettings& settings) const {
    // Issue #51/#33 glue around the pure SttTrimRange (EngineTypes.h).
    // Only a slice that starts at the session head (raw sample 0) can
    // contain the captured start tone, so the tone drop is armed solely
    // there - later segments and a committed-past tail start beyond the
    // window already. With silence trimming disabled the returned range is
    // exactly the legacy trim's (tone drop off a session-head slice, the
    // rest kept whole), so callers need no separate disabled branch.
    std::int64_t tone_drop = 0;
    if (begin <= 0) {
        tone_drop = std::min(tone_window_samples_.load(std::memory_order_relaxed), end);
    }
    std::int64_t pad_samples = 0;
    // Issue #51: the speech-span trim applies only when enabled - disabled,
    // the range must be EXACTLY the legacy tone trim's (a span-less slice
    // keeps the whole candidate minus the tone drop).
    SpeechSpan effective_span{};
    if (settings.silence_trim_enabled) {
        int rate = capture_.SampleRate();
        if (rate <= 0) {
            rate = 16000;
        }
        pad_samples =
            static_cast<std::int64_t>(ClampSilenceTrimPadMs(settings.silence_trim_pad_ms)) *
            rate / 1000;
        effective_span = span;
    }
    return SttTrimRange(begin, end, effective_span, tone_drop, pad_samples);
}

std::vector<float> DictationEngine::SlicePcm(const std::vector<float>& pcm, std::int64_t begin,
                                             std::int64_t end) {
    // Issue #51: raw-range slicing with clamps on both bounds; an
    // over-trimmed (empty or inverted) range yields an empty buffer, never
    // an out-of-range iterator.
    const std::int64_t size = static_cast<std::int64_t>(pcm.size());
    std::int64_t b = begin < 0 ? 0 : begin;
    if (b > size) {
        b = size;
    }
    std::int64_t e = end < 0 ? 0 : end;
    if (e > size) {
        e = size;
    }
    if (e < b) {
        e = b;
    }
    return std::vector<float>(pcm.begin() + static_cast<std::ptrdiff_t>(b),
                              pcm.begin() + static_cast<std::ptrdiff_t>(e));
}

// ---------------------------------------------------------------------------
// Issue #47: the pre-roll buffer (a rolling capture between dictations plus
// an in-memory ring of the last preroll_ms of audio, prepended to each
// session's STT-bound audio so speech that starts as the key goes down
// survives).
// ---------------------------------------------------------------------------

void DictationEngine::RebuildPreRollRing(const EngineSettings& settings) {
    // Issue #47: (re)build the ring to the current window (preroll_ms,
    // clamped, at the capture's rate). The ring exists only while the
    // pre-roll is active - a null ring is what the audio path reads as
    // "pre-roll off" - and preroll_mutex_ serializes the swap against the
    // drain thread's FeedPreRoll writes so a concurrent chunk can never see
    // a half-built ring. In-memory only: no file write anywhere in this path.
    const int ms = ClampPrerollMs(settings.preroll_ms);
    int rate = capture_.SampleRate();
    if (rate <= 0) {
        rate = 16000;
    }
    const std::int64_t capacity =
        PreRollActive(settings)
            ? static_cast<std::int64_t>(ms) * static_cast<std::int64_t>(rate) / 1000
            : 0;
    std::lock_guard<std::mutex> lock(preroll_mutex_);
    if (capacity <= 0) {
        // Zero window (or disabled, or a degenerate rate): no ring at all.
        // PreRollBuffer's Write divides by the capacity, so an empty ring
        // object must never be constructed.
        preroll_ring_.reset();
        return;
    }
    preroll_ring_ = std::make_unique<PreRollBuffer>(static_cast<std::size_t>(capacity));
}

void DictationEngine::ArmPreRollToneMask(const EngineSettings& settings) {
    // Issue #47 (with #33): the stop tone plays AFTER EndSessionCapture has
    // closed the session path, so under a rolling capture the beep is picked
    // up by the still-open mic and would sit at the head of the next
    // session's pre-roll. Mask its window off the ring feed - the rolling
    // counterpart of ToneWindowSamples(), guarded by the exact same conditions
    // PlayTone itself acts on (a stop tone only sounds with sound enabled and
    // a tone feedback attached). The budget is consumed by FeedPreRoll; the
    // approximation is the same one #33 accepts for the start tone (the
    // beep is queued asynchronously and lands a few chunks into the window).
    if (!settings.sound_enabled || tones_ == nullptr) {
        return;
    }
    int rate = capture_.SampleRate();
    if (rate <= 0) {
        rate = 16000;
    }
    const std::int64_t duration_ms = ToneGenerator::StopTone().duration_ms;
    // Issue #50: with the DSP stage on under a rolling capture, the ring
    // feed carries the processed stream - which is the raw stream delayed
    // by the suppressor's bounded emission lag. The beep lands one lag late
    // in the ring, so the budget must extend by the same amount (a full
    // frame covers the lag for any callback size; the extra mask consumes
    // pre-beep silence, never speech). With the DSP off the ring feed is
    // the raw stream and the budget is exact.
    const std::int64_t dsp_pad =
        dsp_active_.load(std::memory_order_relaxed)
            ? static_cast<std::int64_t>(lwf::dsp::NoiseSuppressor::kFrame)
            : 0;
    preroll_tone_skip_samples_.store(duration_ms * rate / 1000 + dsp_pad,
                                     std::memory_order_relaxed);
}

void DictationEngine::FeedPreRoll(const float* samples, std::size_t frame_count) {
    // Issue #47 (drain thread): between-session chunks feed the in-memory
    // ring. They are never scored here (the snapshot is prepended to the
    // NEXT session's audio in BeginCapture - the FSM never arms off pre-roll
    // audio), never handed to STT on their own and never written to disk.
    // A null ring (pre-roll off) drops them - the classic flow has the
    // device closed between sessions anyway.
    //
    // #47/#33 interplay: the stop tone plays while the mic keeps rolling
    // after a session end, so its window is masked off the ring feed exactly
    // the way ProcessAudioChunk masks the start tone's window off VAD scoring at
    // the session head - without this the beep would ride the NEXT session's
    // pre-roll into STT (it precedes the press, inside the prepended
    // window). Same budget arithmetic as tone_skip_samples_: fetch_sub can
    // leave a negative residue, which the positive guards read as spent.
    const float* feed = samples;
    std::size_t feed_count = frame_count;
    if (frame_count > 0) {
        const std::int64_t skip = preroll_tone_skip_samples_.load(std::memory_order_relaxed);
        if (skip > 0) {
            const std::int64_t claimed = preroll_tone_skip_samples_.fetch_sub(
                static_cast<std::int64_t>(frame_count), std::memory_order_relaxed);
            if (claimed > 0) {
                const std::int64_t drop =
                    std::min(claimed, static_cast<std::int64_t>(frame_count));
                feed += drop;
                feed_count = frame_count - static_cast<std::size_t>(drop);
            }
        }
    }
    if (feed_count == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(preroll_mutex_);
    if (preroll_ring_ != nullptr) {
        preroll_ring_->Write(feed, feed_count);
    }
}

std::vector<float> DictationEngine::TakePreRollSnapshot() {
    // Issue #47 (worker): hand out the ring's contents - the last preroll_ms
    // of pre-press audio, oldest-first - and reset the ring for the next
    // session (each press consumes its own pre-roll exactly once).
    std::vector<float> out;
    std::lock_guard<std::mutex> lock(preroll_mutex_);
    if (preroll_ring_ != nullptr) {
        out = preroll_ring_->Snapshot();
        preroll_ring_->Clear();
    }
    return out;
}

std::vector<float> DictationEngine::PrependPreRoll(std::vector<float> pcm) const {
    // Issue #47 (worker): the STT-bound audio is [pre-roll][tone-trimmed
    // recording] - the press order is pre-press audio, then the tone
    // window, then live audio. The caller already trimmed the start tone
    // from the head of the POST-PRESS recording (the beep plays at the
    // press, so it lands at the recording's head, never inside the
    // pre-press audio), so the trim arithmetic of #33 is untouched and the
    // pre-roll reaches STT whole. Gates and offsets stay in recorded space:
    // the pre-roll only feeds STT - it cannot rescue a too-short hold and
    // cannot retroactively arm the FSM.
    if (preroll_audio_.empty()) {
        return pcm;
    }
    std::vector<float> out;
    out.reserve(preroll_audio_.size() + pcm.size());
    out.insert(out.end(), preroll_audio_.begin(), preroll_audio_.end());
    out.insert(out.end(), pcm.begin(), pcm.end());
    return out;
}

std::vector<float> DictationEngine::SessionRecording() const {
    // Issue #50 (re-homed with #31): this buffer holds the PROCESSED
    // stream whenever the DSP is on - it is the session's single STT
    // source in every mode (the capture's raw ring only transports).
    // Issue #31/#47 (worker): the engine owns the session audio for every
    // session - classic ones included. The capture only transports frames
    // through the ring; the drain appends them to session_pcm_ (reserved to
    // the max_recording window at BeginCapture), and this snapshot is the
    // single source the transcription paths read.
    std::lock_guard<std::mutex> lock(session_pcm_mutex_);
    return session_pcm_;
}


DictationEngine::RollingOpenResult DictationEngine::OpenRollingCapture() {
    // Issue #47 (worker): open or confirm the rolling capture. An
    // already-rolling healthy device needs nothing - the recording side has
    // been closed since it opened (the engine owns the session audio while
    // rolling). A device lost while rolling (unplugged between sessions) is
    // re-initialized through the #26 seam first, mirroring the classic
    // Start()-failure recovery, so a session never starts on a dead device;
    // Reinitialize() failures surface as Unrecoverable (the press answers
    // with MicUnavailable like a classic Start() failure). BeginRolling()
    // returning false is NoRollingPath - this capture has no rolling side
    // (the IAudioCapture default - the degraded Windows fallback and the
    // light build's NullAudioCapture), and the caller keeps the classic
    // Start()/Stop() flow with an empty ring, per the interface contract.
    if (rolling_open_ && !capture_.DeviceLost()) {
        return RollingOpenResult::Rolling;
    }
    if (capture_.DeviceLost()) {
        try {
            if (!capture_.Reinitialize()) {
                return RollingOpenResult::Unrecoverable;
            }
        } catch (const std::exception& e) {
            lwf::Log::Debug(std::string("capture reinit during pre-roll open failed: ") + e.what());
            return RollingOpenResult::Unrecoverable;
        }
    }
    if (!capture_.BeginRolling()) {
        rolling_open_ = false;
        return RollingOpenResult::NoRollingPath;
    }
    rolling_open_ = true;
    // The honest indicator the issue asks for, once per closed->open
    // transition (boot, settings re-enable, recovery) - not per session.
    sink_.OnStatus("pre-roll: microphone stays open between dictations");
    return RollingOpenResult::Rolling;
}

void DictationEngine::ManageRollingCapture() {
    // Issue #47 (worker, called from Tick while not capturing): keep the
    // rolling capture in step with the settings. Opening happens once per
    // closed->open transition; a failed open retries at most every 5 s so a
    // dead mic cannot spam the backend, while a device that appears later is
    // picked up without waiting for a press. Disabling the pre-roll (or
    // pausing dictation) closes the mic - a paused engine must not keep
    // listening.
    const EngineSettings settings = SettingsSnapshot();
    if (!PreRollActive(settings) || !settings.dictation_enabled) {
        if (rolling_open_) {
            try {
                capture_.Stop();
            } catch (const std::exception& e) {
                lwf::Log::Debug(std::string("capture stop while closing pre-roll failed: ") +
                                e.what());
            }
            rolling_open_ = false;
            // A deliberate close (settings flip, pause) is not a failure -
            // clear the reopen rate limit so the next enable opens the mic
            // immediately instead of waiting out a failed-open backoff.
            rolling_retry_after_ms_ = 0;
            sink_.OnStatus("pre-roll: microphone closed between dictations");
        }
        return;
    }
    if (rolling_open_) {
        return;
    }
    const std::int64_t now = clock_.NowMs();
    if (now < rolling_retry_after_ms_) {
        return;
    }
    rolling_retry_after_ms_ = now + 5000;
    try {
        OpenRollingCapture();
    } catch (const std::exception& e) {
        lwf::Log::Debug(std::string("pre-roll capture open failed: ") + e.what());
    }
}

void DictationEngine::EndSessionCapture() {
    // Issue #47 (worker): the shared session-end capture step for every
    // session exit (StopAndTranscribe, DiscardCapture, HandleCancel,
    // HandleMicLost). A pre-roll session returns to rolling mode: the device
    // stays open and frames keep flowing into the transport ring. A classic
    // session stops the device exactly as before. The RING (pre-roll) resets
    // here so the ended session's audio cannot leak into the next session's
    // pre-roll: the next pre-roll is strictly the audio captured after this
    // point. The pending snapshot (preroll_audio_) deliberately does NOT: it
    // was detached from the ring at BeginCapture and belongs to the session
    // being ended - the transcription paths read it after this step
    // (StopAndTranscribe's one-shot and tail slices) - and the next
    // BeginCapture overwrites it.
    //
    // Issue #31/#25: the drain runs once more BEFORE session_capture_open_
    // flips, with the session path still open, so the in-flight frames the
    // classic Stop() delivered into the transport ring (the stop's device
    // drain) land in the ending session's audio exactly like the recording
    // append they used to perform on the audio thread - the utterance's
    // tail survives the transport. A rolling session drains the same way;
    // a frame delivered after this drain lands in the (reset) pre-roll, at
    // most one callback late, by design.
    DrainCaptureAudio();
    const EngineSettings settings = SettingsSnapshot();
    bool device_stopped = false;
    if (PreRollActive(settings) && settings.dictation_enabled) {
        if (OpenRollingCapture() != RollingOpenResult::Rolling) {
            // Rolling capture unavailable (no rolling path, or its recovery
            // failed): close the device like the classic flow until Tick's
            // manager retries.
            try {
                capture_.Stop();
            } catch (const std::exception& e) {
                lwf::Log::Debug(std::string("capture stop during session end failed: ") +
                                e.what());
            }
            rolling_open_ = false;
            device_stopped = true;
        }
    } else {
        try {
            capture_.Stop();
        } catch (const std::exception& e) {
            lwf::Log::Debug(std::string("capture stop during session end failed: ") + e.what());
        }
        rolling_open_ = false;
        device_stopped = true;
    }
    // The Stop() above (classic path) delivered the drained tail into the
    // ring while the session path was still open - one final drain picks it
    // up before the close (the order matters: the drain, then the flip).
    DrainCaptureAudio();
    session_capture_open_.store(false, std::memory_order_release);
    // Issue #50: a stopped device is the one safe point to touch the DSP
    // stage from this (worker) thread - no audio callback can run it now.
    // A stopped session flushes the suppressor's held-back tail (its
    // bounded emission lag) into session_pcm_, which is a DSP session's
    // STT source: the session's recorded length then equals the processed
    // stream's consumed count exactly, so every raw-space slice (tone drop,
    // speech span, streaming commit offsets) lands on the sample it names.
    // A ROLLING session cannot flush here (its device keeps streaming into
    // the stage) and does not need to: the held-back tail emerges into the
    // ring right after this step and rides the next session's pre-roll into
    // STT - at most one frame of boundary shift, documented with the stage.
    if (device_stopped && dsp_active_.load(std::memory_order_relaxed)) {
        const auto drained = dsp_.Flush();
        if (drained.second > 0) {
            std::lock_guard<std::mutex> lock(session_pcm_mutex_);
            session_pcm_.insert(session_pcm_.end(), drained.first,
                                drained.first + drained.second);
        }
    }
    {
        std::lock_guard<std::mutex> lock(preroll_mutex_);
        if (preroll_ring_ != nullptr) {
            preroll_ring_->Clear();
        }
    }
}

void DictationEngine::HandleEvent(const EngineEvent& event) {
    // Issue #19: the single dictation_enabled gate. While dictation is
    // paused the engine drops the session-starting events here - PttPress
    // and Toggle would open the mic, CommandMode arms a selection capture,
    // PasteLast injects the last transcript, and Retry (#53) injects the
    // held failed clip's transcript - so the Windows main loop and
    // the Linux daemon post every hotkey event ungated. PttRelease and
    // Cancel always pass: a release racing the pause still ends its session
    // cleanly (the pause itself posted a Cancel), and Quit is the shutdown
    // path, never a dictation action.
    if (!SettingsSnapshot().dictation_enabled) {
        switch (event.type) {
            case EngineEventType::PttPress:
            case EngineEventType::Toggle:
            case EngineEventType::CommandMode:
            case EngineEventType::PasteLast:
            case EngineEventType::Retry:
                return;
            case EngineEventType::PttRelease:
            case EngineEventType::Cancel:
            case EngineEventType::Quit:
                break;
        }
    }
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
        case EngineEventType::Retry:
            HandleRetry();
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
    // #139: release_hangover_ms is a tail window, not a new-session lockout.
    // A fresh PTT press inside it resumes the still-open capture instead of
    // being silently discarded. The next release arms a new tail deadline.
    if (CurrentState(fsm_) == State::CAPTURING &&
        hangover_deadline_ms_ > 0 && event.timestamp_ms < hangover_deadline_ms_) {
        hangover_deadline_ms_ = 0;
        hangover_release_ms_ = 0;
        hangover_release_samples_ = -1;
        sink_.OnStatus("push-to-talk resumed during release hangover");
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
    // #139: with no VAD, a PTT release enters CAPTURING immediately and arms
    // the tail window. The double-tap Toggle then used to stop/transcribe
    // that first tap (or be ignored after it finished), never entering
    // hands-free. Cancel the pending release while it is still live and
    // convert the existing session in place; this also preserves its audio.
    if (state == State::CAPTURING && hangover_deadline_ms_ > 0 &&
        now_ms < hangover_deadline_ms_) {
        hangover_deadline_ms_ = 0;
        hangover_release_ms_ = 0;
        hangover_release_samples_ = -1;
        SetHandsFree(true);
        sink_.OnStatus("hands-free dictation enabled");
        return;
    }
    if (state == State::IDLE) {
        if (!fsm_.TriggerEvent(Trigger::HOTKEY_PRESS)) {
            return;
        }
        // R01-4 (#44): the flag is a property of a session that actually
        // started - set it only after the FSM accepted the press, so the
        // trigger-failure exit cannot leak a stale hands-free flag into the
        // next session (the same class of leak the BeginCapture failure path
        // used to have).
        SetHandsFree(true);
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
        // Issue #25: stopping the capture at the release discarded the
        // frames still in flight plus any tail audio after the release,
        // clipping the last syllable of an utterance. While the mic is
        // still healthy, arm the release hangover instead: the device stays
        // hot through the window (in-flight/tail frames keep landing in
        // the recording), and Tick() fires the same StopAndTranscribe once
        // the deadline passes. A zero hangover, a lost mic or any other
        // session exit (Cancel, timeout, shutdown) ends the session
        // immediately exactly like before - nothing here blocks the audio
        // callback.
        const int hangover_ms = SettingsSnapshot().release_hangover_ms;
        if (hangover_ms > 0 && !capture_.DeviceLost()) {
            hangover_deadline_ms_ = now_ms + hangover_ms;
            hangover_release_ms_ = now_ms;
            // W01-3/#25: freeze the recording size at the release point so
            // the frames this window is about to collect cannot count toward
            // the min_hold_ms gate in StopAndTranscribe() - only audio the
            // key was still down for may.
            hangover_release_samples_ = total_samples_.load(std::memory_order_relaxed);
            return;
        }
        StopAndTranscribe(now_ms, false);
        return;
    }
    if (state == State::ARMED) {
        const bool too_short = (now_ms - press_ms_) < SettingsSnapshot().min_hold_ms;
        SetHandsFree(false);
        // #32/#140: a quiet voice or weak mic that never crosses VAD may
        // still be rescued, but ONLY after ScoreVadWindows has observed
        // consecutive VAD-negative windows above the calibrated RMS floor
        // for at least kQuietSpeechMinimumDurationMs (200 ms). A single noise peak,
        // click or low-level room tone cannot set this evidence flag.
        // The VAD_SPEECH trigger moves ARMED to CAPTURING so the ordinary
        // min_tap_samples, min_hold_ms, cleanup and injection gates still
        // apply. Missing/throwing VAD scores do not count as quiet speech.
        if (!too_short && audio_energy_.load(std::memory_order_relaxed)) {
            sink_.OnStatus("no vad speech; transcribing audio anyway");
            speech_started_.store(true);
            fsm_.TriggerEvent(Trigger::VAD_SPEECH);
            StopAndTranscribe(now_ms, false);
            return;
        }
        DiscardCapture(too_short ? "tap shorter than the minimum hold time"
                                 : "no speech detected");
    }
}

void DictationEngine::BeginCapture(std::int64_t now_ms) {
    press_ms_ = now_ms;
    capture_start_ms_ = now_ms;
    // Issue #25: a fresh session must not inherit a stale hangover window.
    hangover_deadline_ms_ = 0;
    hangover_release_ms_ = 0;
    hangover_release_samples_ = -1;
    last_speech_ms_.store(now_ms, std::memory_order_relaxed);
    vad_window_count_.store(0, std::memory_order_relaxed);
    speech_window_count_.store(0, std::memory_order_relaxed);
    speech_started_.store(false);
    // #32/#140: per-session calibrated energy marker - a stale true would
    // rescue the next silent hold as "transcribing audio anyway".
    audio_energy_.store(false, std::memory_order_relaxed);
    quiet_energy_samples_ = 0;
    cancel_requested_.store(false);
    // IB-33 (#33): reset the session tone window before the device can
    // deliver audio; it is (re)armed below before the capture starts so
    // even a chunk delivered in the Start() gap is already masked.
    tone_window_samples_.store(0, std::memory_order_relaxed);
    tone_skip_samples_.store(0, std::memory_order_relaxed);
    // Issue #47: a fresh session starts with a clean ring-feed tone mask - a
    // residual stop-tone budget from the previous session end must not eat
    // the next between-session audio.
    preroll_tone_skip_samples_.store(0, std::memory_order_relaxed);
    {
        // R21-1/R06-3: reset the shared stream state under the same lock the
        // drain thread's marker updates and the commit decision use.
        // Issue #51: the speech span resets here too - a stale span would
        // trim the next session's audio at the previous session's
        // boundaries.
        std::lock_guard<std::mutex> lock(commit_mutex_);
        total_samples_.store(0);
        silence_start_samples_.store(-1);
        committed_samples_.store(0);
        speech_seen_.store(false);
        first_speech_sample_.store(-1, std::memory_order_relaxed);
        last_speech_end_sample_.store(-1, std::memory_order_relaxed);
    }
    {
        std::lock_guard<std::mutex> lock(vad_mutex_);
        vad_leftover_.clear();
        // Issue #51: the raw anchor is re-armed by the first staged sample of
        // the session; zero it for hygiene so a stale index is never read.
        vad_leftover_start_ = 0;
    }
    // issue #21: a recurrent VAD provider (Silero) carries state and a
    // trailing context across utterances; without a reset here the first
    // windows of a new session would be scored against the previous one
    // (false or missed onsets). Reset once per session; the light build
    // runs with vad_ == nullptr, so guard like every other VAD call site.
    if (vad_ != nullptr) {
        vad_->Reset();
    }
    if (streamer_) {
        streamer_->Begin();
        // Issue #52: belt-and-braces - a fresh session starts with an empty
        // live partial line. Every session end (StopAndTranscribe, discard,
        // cancel) already cleared it, so this only ever fires after an
        // abnormal end (e.g. an engine Stop() mid-session) left one behind.
        // Begin() above took the streamer's lock, so the partial_live_ read
        // inside the clear is ordered behind any notification that ever
        // fired - the latch cannot be seen stale here.
        ClearPartialTranscript();
    }
    // #48 (mic picker): consume a pending mic switch BEFORE the device
    // starts - this is the one moment between sessions where the capture is
    // guaranteed stopped, so the re-open (SetDeviceName -> Reinitialize)
    // cannot race the audio callback. See SetMicDevice().
    ApplyPendingMicDevice();
    const EngineSettings settings = SettingsSnapshot();
    // Issue #47: pick this session's mode. A rolling session keeps the
    // already-open device and the engine-side session_pcm_ is its audio; a
    // classic session runs the capture's Start()/Stop() cycle as before.
    // (Read before the #33 tone-window arm below: the rolling verdict also
    // decides whether the #50 DSP emission-lag padding applies to the tone
    // mask.)
    const bool rolling = PreRollActive(settings);
    // Issue #50: apply the DSP stage's per-session snapshot. The flags are
    // atomics (the rolling branch below runs while the device may still be
    // streaming between-session chunks into the stage on the audio thread);
    // the stage's internal config beyond them only changes at the classic
    // ResetPipe point below, where the device is provably stopped. Settings
    // changes mid-session apply at the NEXT session - the same restart-only
    // class as the other EngineSettings consumers on the daemon.
    dsp_.Configure(settings.noise_suppression_enabled,
                   ClampNoiseStrength(settings.noise_suppression_strength),
                   settings.agc_enabled);
    dsp_active_.store(settings.noise_suppression_enabled || settings.agc_enabled,
                     std::memory_order_relaxed);
    // IB-33 (#33): the start tone plays while the capture is already
    // recording, so on open speakers the beep lands at the head of the
    // session audio. Mask it instead of delaying the capture start
    // (first-word latency matters; pre-roll is issue #47): record the
    // tone window here - non-zero only when the tone actually plays -
    // and drop it from VAD scoring (the drain's ProcessAudioChunk) and
    // from the head of every STT-bound slice (SttBoundRange). Arming
    // BEFORE capture_.Start() is what closes the race: a chunk delivered
    // in the sub-millisecond gap between Start() and a post-Start() store
    // would otherwise be scored unmasked.
    //
    // Issue #50 (#33 interplay): on a ROLLING capture the processed stream
    // is continuous, so the beep sits at the position the suppressor's
    // emission lag shifts it by (the ring feed hears the delayed stream)
    // - pad the window by one analysis frame so the mask still covers the
    // whole beep (a frame, not the exact lag, so odd callback sizes that
    // momentarily deepen the lag stay covered too; the extra mask eats
    // post-beep silence, never speech). The pad applies only on top of a
    // real tone window: ToneWindowSamples() is already zero whenever the
    // tone does not play (sound off / no feedback attached), and padding a
    // zero window would trim one frame of the user's first real samples
    // for a beep that never sounded. A classic session gets no pad either:
    // its pipe is ResetPipe'd below, so the processed stream is
    // content-aligned from raw sample 0 and the tone budget covers the
    // beep verbatim like the pre-#50 engine.
    const std::int64_t tone_base = ToneWindowSamples(settings);
    const std::int64_t tone_window =
        tone_base +
        ((tone_base > 0 && rolling && dsp_active_.load(std::memory_order_relaxed))
             ? static_cast<std::int64_t>(lwf::dsp::NoiseSuppressor::kFrame)
             : 0);
    tone_window_samples_.store(tone_window, std::memory_order_relaxed);
    tone_skip_samples_.store(tone_window, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(session_pcm_mutex_);
        session_pcm_.clear();
        int rate = capture_.SampleRate();
        if (rate <= 0) {
            rate = 16000;
        }
        const std::int64_t reserve_samples =
            static_cast<std::int64_t>(settings.max_recording_ms) * rate / 1000 +
            static_cast<std::int64_t>(drain_scratch_.size()) * 2;
        if (reserve_samples > 0) {
            session_pcm_.reserve(static_cast<std::size_t>(reserve_samples));
        }
    }
    // Issue #47: open the session path FIRST, then take the pre-roll
    // snapshot. A chunk that lands between the two steps takes the session
    // path (against the fresh counters above, tone-masked) and is NOT in the
    // snapshot - the snapshot keeps strictly pre-press audio, so nothing is
    // double-fed or lost across the session boundary. The ring stops
    // receiving from this store on.
    session_capture_open_.store(true, std::memory_order_release);
    preroll_audio_ = TakePreRollSnapshot();
    try {
        // Issue #47: whether this session opens the device through the
        // classic Start() below. A rolling session keeps the already-open
        // device (Tick's manager opens it at IDLE; a first press that lands
        // before any Tick, or a device lost while rolling, opens/recovers it
        // here through the same #26 seam the classic Start() failure path
        // uses). The cold-start session gets no pre-roll (the ring only just
        // began filling); every later session does.
        bool classic_start = !rolling;
        if (rolling) {
            const RollingOpenResult opened = OpenRollingCapture();
            if (opened == RollingOpenResult::Unrecoverable) {
                // #26 contract: one bounded recovery attempt per PRESS - arm
                // the Tick manager's retry backoff here so the immediate
                // Tick after this failed press does not reinitialize the
                // dead device a second time within the same turn.
                rolling_retry_after_ms_ = now_ms + 5000;
                throw std::runtime_error("capture cannot open for pre-roll");
            }
            if (opened == RollingOpenResult::NoRollingPath) {
                // This capture has no rolling side (the IAudioCapture
                // default - the degraded Windows fallback and the light
                // build's NullAudioCapture): per the interface contract the
                // session runs the classic Start()/Stop() flow and the ring
                // simply stays empty. Issue #31: the session bookkeeping no
                // longer flips - the engine owns the session audio for
                // classic sessions too, and a null capture delivers no
                // audio into session_pcm_ either way.
                classic_start = true;
            }
        }
        if (classic_start) {
            // Issue #47: a classic session must not Start() a device that is
            // still rolling from a settings flip mid-idle - close it first
            // so the device-level start never sees a running device.
            if (rolling_open_) {
                try {
                    capture_.Stop();
                } catch (const std::exception& e) {
                    lwf::Log::Debug(
                        std::string("rolling capture close before classic session failed: ") +
                        e.what());
                }
                rolling_open_ = false;
            }
            // Issue #50: with the device provably stopped this is the safe
            // point to reset the DSP stage's streaming pipe - the previous
            // stream's held-back tail (up to one frame) must not leak into
            // this session's head, and a fresh pipe makes the processed
            // stream content-aligned from raw sample 0 (which is why the
            // tone window above needed no lag padding for this path). The
            // noise-floor estimate and AGC/gain followers are kept by
            // design: a fan does not restart its learning per dictation.
            if (dsp_active_.load(std::memory_order_relaxed)) {
                dsp_.ResetPipe();
            }
            // #26 (mic recovery): one bounded recovery attempt per press. A
            // Start() failure (device unplugged since the last session, audio
            // backend restarted) first asks the capture to re-enumerate and
            // re-initialize its device, then retries Start() exactly once -
            // never more. A capture without a recovery path (Reinitialize()
            // returning false, the IAudioCapture default) keeps the previous
            // single-attempt behavior.
            try {
                capture_.Start();
            } catch (const std::exception&) {
                bool reinitialized = false;
                try {
                    reinitialized = capture_.Reinitialize();
                } catch (const std::exception& reinit_error) {
                    lwf::Log::Debug(std::string("capture reinit after start failure failed: ") +
                                    reinit_error.what());
                }
                if (!reinitialized) {
                    throw;  // the original start failure surfaces as MicUnavailable below
                }
                capture_.Start();  // single retry; a second failure surfaces below
            }
        }
        if (settings.sound_enabled) {
            PlayTone(ToneGenerator::StartTone());
        }
    } catch (const std::exception& e) {
        EmitError(ErrorCode::MicUnavailable, e.what());
        // R01-4 (#44): the session is over before it started - a stale
        // hands-free flag here would auto-end the NEXT push-to-talk session
        // on silence. Covers every BeginCapture caller (PTT press, hands-free
        // toggle, command mode): none of them can leave the flag set behind a
        // failed start.
        SetHandsFree(false);
        // R01-2: the session is over - a stale command-mode flag would hijack
        // the NEXT dictation into an LLM edit.
        ClearCommandMode();
        // Issue #47: the session never opened - close the session path and
        // drop the pre-roll snapshot so between-session audio feeds the ring
        // again instead of sitting in a dead session's state.
        session_capture_open_.store(false, std::memory_order_release);
        preroll_audio_.clear();
        if (CurrentState(fsm_) == State::ARMED) {
            fsm_.TriggerEvent(Trigger::HOTKEY_RELEASE);
        }
    }
}

void DictationEngine::StopAndTranscribe(std::int64_t now_ms, bool timeout_fired) {
    (void)timeout_fired;
    // Issue #25: the session is ending now - retire any armed release
    // hangover so a later Tick cannot resurrect it. The release-point sample
    // snapshot is read first: the min_hold_ms gate below clamps the recorded
    // contribution with it, so the tail window cannot satisfy the gate.
    const std::int64_t release_samples = hangover_release_samples_;
    hangover_deadline_ms_ = 0;
    hangover_release_ms_ = 0;
    hangover_release_samples_ = -1;
    // R01-4: every session exit clears hands-free, or a later push-to-talk
    // session would be auto-ended by the stale flag.
    SetHandsFree(false);
    // Issue #47: the shared session-end capture step - classic Stop() (the
    // drain keeps the in-flight tail, #25) or a return to rolling mode; it
    // also closes the session path and resets the pre-roll state.
    EndSessionCapture();
    const EngineSettings settings = SettingsSnapshot();
    if (settings.sound_enabled) {
        // Issue #47 (with #33): the stop tone is about to play while a rolling
        // capture keeps the mic open - mask its window off the ring feed so
        // the beep cannot ride the next session's pre-roll into STT (classic
        // sessions have the mic stopped here, so the mask only arms for the
        // rolling case and is consumed or discarded harmlessly).
        ArmPreRollToneMask(settings);
        PlayTone(ToneGenerator::StopTone());
    }
    // Issue #47: SessionRecording() picks the ended session's audio - the
    // engine-side buffer for a rolling session (stable: the session path
    // closed in EndSessionCapture above, so no more appends), the capture's
    // recording for a classic one (stable: the device stopped there). The
    // gates below run on this post-press audio on purpose: the pre-roll only
    // feeds STT and never rescues a too-short hold.
    const std::vector<float> full = SessionRecording();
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
    // tick while long recordings are appended). Issue #25 breaks the "never
    // more audio than the hold" premise: the release hangover keeps the
    // mic hot after the release, so the recording can outrun the hold by
    // the tail window (a 120 ms hold plus the 200 ms default tail recorded
    // 320 ms and sailed past the gate). The recorded contribution is
    // therefore clamped to the release-point snapshot taken in
    // HandleRelease() - only frames delivered while the key was still down
    // may satisfy the gate - while the wall term keeps measuring the user's
    // hold (Tick passes the release timestamp, not the deadline), so a
    // long real hold with a short recording still passes on the wall term.
    // Paths that never armed a window see no snapshot (-1) and keep the
    // plain max.
    {
        int rate = capture_.SampleRate();
        if (rate <= 0) {
            rate = 16000;
        }
        const std::int64_t wall_hold_ms = now_ms - press_ms_;
        const std::int64_t recorded_samples =
            release_samples >= 0
                ? std::min<std::int64_t>(static_cast<std::int64_t>(full.size()), release_samples)
                : static_cast<std::int64_t>(full.size());
        const std::int64_t recorded_ms = recorded_samples * 1000 / rate;
        const std::int64_t effective_hold_ms = std::max(wall_hold_ms, recorded_ms);
        if (effective_hold_ms < static_cast<std::int64_t>(settings.min_hold_ms)) {
            sink_.OnStatus("tap ignored: shorter than min_hold_ms");
            ClearCommandMode();
            FailToIdle(fsm_);
            return;
        }
    }

    // Issue #22: window-unit speech ratio (512-sample windows scored on
    // both sides); the streaming-segment commit site above uses the same
    // SpeechWindowRatio() helper.
    const double speech_ratio = SpeechWindowRatio();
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
            tail = TakeTail(settings);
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
        // IB-33 (#33): the start tone was captured into the head of the
        // recording, so drop its window before any loudness boost or STT
        // call. The min_tap_samples / min_hold gates above ran on the raw
        // recording on purpose - the too-short discard behavior is unchanged.
        // Issue #51: with trimming on, the same slice computation also cuts
        // the leading silence before the speech span's padded head and the
        // trailing silence past its padded tail (the release hangover's
        // quiet tail beyond the pad included); a span-less session (#32
        // rescue - no speech window ever scored) keeps the tone-trim-only
        // behavior. capture_.Stop() above fences the drain, so the
        // span snapshot is consistent here without the commit lock.
        // Issue #47: the pre-roll snapshot is prepended AFTER the trim - the
        // beep plays at the press, so it lives at the head of the post-press
        // recording, never in the pre-press audio; the trim still targets
        // exactly the tone window, and the pre-roll reaches STT whole.
        const SpeechSpan span = SpeechSpanSnapshot();
        const auto range =
            SttBoundRange(0, static_cast<std::int64_t>(full.size()), span, settings);
        std::vector<float> pcm = PrependPreRoll(SlicePcm(full, range.first, range.second));
        if (settings.quiet_speech_boost) {
            // Issue #22: the boost's speech ratio still sees the raw audio -
            // same contract as the tone trim; only the STT-bound content is
            // sliced.
            pcm = AudioGain::NormalizeLoudness(pcm, true, speech_ratio);
        }
        try {
            raw = stt_.Transcribe(pcm);
        } catch (const std::exception& e) {
            EmitError(ErrorCode::SttFailed, e.what());
            // Issue #53: the session's audio existed and nothing was
            // injected, so it is exactly the "failed dictation" the issue
            // describes - hold the STT-bound slice in the bounded
            // last-recording holder so a Retry can recover it without
            // speaking again. Every deliberate exit (cancel, too-short tap,
            // discard) keeps its honest discard; only this unrecovered
            // failure holds a clip.
            HoldRetryClip(pcm, settings);
            ClearCommandMode();
            FailToIdle(fsm_);
            return;
        }
    }

    // Issue #52: the session's streaming phase has drained (Finish() waits
    // for the segment queue, and the streamer notifies under its lock, so
    // every committed partial has been delivered by this point) - clear the
    // live line before the final result takes over, whatever its outcome.
    ClearPartialTranscript();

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

    // P0-5 (audit H4) + P2-4 (FR-14): the shared report-and-inject tail
    // (issue #53 factored it out of this method so HandleRetry delivers a
    // recovered dictation through the exact same pipeline). See
    // ReportAndInject; duration_ms measures the session that produced the
    // audio (capture_start_ms_ > 0 in the normal path).
    if (ReportAndInject(raw, final_text, settings,
                        capture_start_ms_ > 0 ? clock_.NowMs() - capture_start_ms_ : 0)) {
        CompleteToIdle(fsm_);
    }
}

// Issue #53: hold a failed dictation's audio in the bounded last-recording
// holder and surface the availability. The clip kept is the exact STT-bound
// slice (post tone-window trim, post loudness boost) so a retry re-runs the
// same content through the then-current provider deterministically. The
// bound: max_recording_ms at the capture rate (a session is already capped
// to it by Tick, so the clamp is defense in depth for clock anomalies - an
// oversized clip keeps its most recent cap-worth, the tail with the final
// words). Memory-only: nothing here touches a disk, a log, or the sink's
// audio seam - the sink learns only THAT a clip is held.
void DictationEngine::HoldRetryClip(const std::vector<float>& pcm,
                                    const EngineSettings& settings) {
    int rate = capture_.SampleRate();
    if (rate <= 0) {
        rate = 16000;
    }
    std::vector<float> held = pcm;
    const std::int64_t cap =
        static_cast<std::int64_t>(settings.max_recording_ms) * rate / 1000;
    if (cap > 0 && static_cast<std::int64_t>(held.size()) > cap) {
        held.erase(held.begin(), held.end() - static_cast<std::ptrdiff_t>(cap));
    }
    {
        std::lock_guard<std::mutex> lock(retry_mutex_);
        retry_pcm_ = std::move(held);
    }
    sink_.OnStatus("retry available: last failed dictation held in memory");
    sink_.OnRetryAvailable(true);
}

void DictationEngine::HandleRetry() {
    // Issue #53: re-run transcription of the held clip through the CURRENT
    // stt_ provider - in a full build that reference is the live SttRouter,
    // which reads provider/consent/key sources at call time, so a provider
    // switch (or consent/key change) made after the failure genuinely applies
    // at retry time. The recovery then follows the normal pipeline
    // (hallucination filter, dictionary/cleanup, history report, inject).
    // #53 P1: a retry is its own bounded operation, so it starts with a
    // clean cancel slate - the same rationale as the BeginCapture reset.
    // The flag is otherwise only cleared there: a Cancel landing at IDLE
    // (HandleCancel returns early) or the pause path's RequestCancel from
    // SetDictationEnabled(false) leaves it set, so every later retry would
    // discard its recovered transcript with a misleading "cancelled during
    // retry" status until a fresh recording resets it.
    cancel_requested_.store(false);
    std::vector<float> pcm;
    {
        std::lock_guard<std::mutex> lock(retry_mutex_);
        pcm = retry_pcm_;
    }
    if (pcm.empty()) {
        sink_.OnStatus("nothing to retry");
        return;
    }
    const EngineSettings settings = SettingsSnapshot();
    int rate = capture_.SampleRate();
    if (rate <= 0) {
        rate = 16000;
    }
    // A retry is a fresh transcription attempt, not a continuation of the
    // failed utterance: reset any per-utterance provider state (the router's
    // cloud latch - a same-provider retry after a transient cloud failure
    // must be able to try the cloud again, not stay latched to local).
    // Same discovery seam StreamingDictator uses in its ctor.
    if (IUtteranceListener* utterance = dynamic_cast<IUtteranceListener*>(&stt_)) {
        utterance->OnUtteranceBegin();
    }
    std::string raw;
    try {
        raw = stt_.Transcribe(pcm);
    } catch (const std::exception& e) {
        // Honest failure again, and the clip stays held: a retry after
        // another provider/settings change remains possible (single slot,
        // bounded, replaced by the next failed session or cleared at
        // engine shutdown).
        EmitError(ErrorCode::SttFailed, e.what());
        return;
    }
    if (cancel_requested_.load()) {
        // The abort discards this attempt's result like every other
        // mid-flight cancel; the clip stays held - the user may retry again.
        sink_.OnStatus("cancelled during retry, result discarded");
        return;
    }
    // The transcription produced something, so the clip has served its
    // purpose whatever the downstream outcome: a re-retry of the same audio
    // would repeat the same transcript, and a hallucination-only or empty
    // result is a completed (honestly reported) attempt, not an unrecovered
    // failure. Release the slot before delivering so the sink toggle cannot
    // lag a failed injection.
    {
        std::lock_guard<std::mutex> lock(retry_mutex_);
        retry_pcm_.clear();
    }
    sink_.OnRetryAvailable(false);

    // W03-1 (same filter as the normal path): a marker-only transcript is
    // dropped to empty here so the empty-transcript exit below takes over.
    raw = WhisperText::FilterHallucinations(raw);

    const std::string final_text = pipeline_.Process(raw, settings.dictionary_fuzzy);
    if (final_text.empty()) {
        sink_.OnStatus("nothing to inject");
        return;
    }
    // The held clip is the whole story of this recovered dictation; its
    // sample span at the capture rate is the honest duration (the failed
    // session's wall-clock span is gone by retry time).
    const std::int64_t duration_ms =
        static_cast<std::int64_t>(pcm.size()) * 1000 / rate;
    ReportAndInject(raw, final_text, settings, duration_ms);
}

bool DictationEngine::ReportAndInject(const std::string& raw, const std::string& final_text,
                                      const EngineSettings& settings,
                                      std::int64_t duration_ms) {
    // P0-5 (audit H4): report the completed dictation before injection so
    // the transcript survives an injection failure (FR-10 no-silent-loss:
    // delivered text, saved text, or a stated reason - never nothing).
    {
        HistoryEntry entry;
        entry.timestamp = clock_.NowEpochSeconds();
        entry.raw = raw;
        entry.text = final_text;
        entry.duration_ms = duration_ms > 0 ? duration_ms : 0;
        // W03-4: debug transcript logging, wired. Same text that is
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
        return false;
    } catch (const std::exception& e) {
        EmitError(ErrorCode::InjectFailed, e.what());
        FailToIdle(fsm_);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(text_mutex_);
        last_text_ = final_text;
    }
    // P2-4 (FR-14): the delivery outcome is a structured signal, not a
    // status string to parse - the daemon's counters ride on it.
    if (injector_.LastOutcome() == InjectionOutcome::ClipboardOnly) {
        sink_.OnDictationCopied();
        sink_.OnStatus("copied to clipboard; manual paste required");
    } else {
        sink_.OnDictationInjected();
        sink_.OnStatus("injected: text ready");
    }
    return true;
}

bool DictationEngine::RetryAvailable() const {
    std::lock_guard<std::mutex> lock(retry_mutex_);
    return !retry_pcm_.empty();
}

void DictationEngine::DiscardCapture(const char* reason) {
    // Issue #25: the session is over - a pending hangover deadline must not
    // outlive it.
    hangover_deadline_ms_ = 0;
    // R01-4: the session is over - a stale hands-free flag would auto-end a
    // later push-to-talk session.
    SetHandsFree(false);
    // R01-2: a stale command-mode flag would hijack the NEXT dictation into
    // an LLM edit; drop the pending selection like HandleCancel does.
    ClearCommandMode();
    RequestCancel();
    // Issue #47: the shared session-end capture step (classic Stop() or a
    // return to rolling mode) - also closes the session path and resets the
    // pre-roll state so the discarded audio cannot leak into the next
    // session's pre-roll.
    EndSessionCapture();
    // Issue #52: the discarded session's live partial line must not outlive
    // it - and RequestCancel() above already ordered this clear behind any
    // in-flight streamer notification, so no partial can follow it.
    ClearPartialTranscript();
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
        if (injector_.LastOutcome() == InjectionOutcome::ClipboardOnly) {
            sink_.OnDictationCopied();
            sink_.OnStatus("last transcript copied; manual paste required");
        } else {
            sink_.OnDictationInjected();
            sink_.OnStatus("last transcript delivered");
        }
    } catch (const std::exception& e) {
        sink_.OnError(ErrorCode::InjectFailed, e.what());
    }
}

void DictationEngine::HandleCancel() {
    const State state = CurrentState(fsm_);
    if (state == State::IDLE || state == State::EMITTING) {
        return;
    }
    // Issue #25: a Cancel during an armed hangover discards immediately -
    // the existing cancel path must not wait out the tail window, and the
    // stale deadline must not resurrect the discarded session.
    hangover_deadline_ms_ = 0;
    // R01-4: cancel ends the session - drop hands-free or a later
    // push-to-talk session is auto-ended by the stale flag.
    SetHandsFree(false);
    if (in_command_mode_.exchange(false) && command_ != nullptr) {
        command_->CancelPending();
    }
    RequestCancel();
    // Issue #47: the shared session-end capture step (classic Stop() or a
    // return to rolling mode) - also closes the session path and resets the
    // pre-roll state, per the issue's cancel-must-reset-the-ring contract.
    EndSessionCapture();
    // Issue #52: the cancel path clears the live partial line. RequestCancel()
    // above took the streamer's lock, so any in-flight notification has
    // completed and none can follow - the clear is final.
    ClearPartialTranscript();
    if (state == State::ARMED || state == State::CAPTURING || state == State::TRANSCRIBING) {
        fsm_.TriggerEvent(Trigger::CANCEL);
    }
    sink_.OnStatus("cancelled");
}

void DictationEngine::HandleMicLost() {
    // R01-4: the session is over either way - a stale hands-free flag must
    // not auto-end a later push-to-talk session.
    // Issue #25: no tail window can complete on a dead mic - retire it.
    hangover_deadline_ms_ = 0;
    // R01-2: the session is over - a stale command-mode flag would hijack the
    // NEXT dictation into an LLM edit. R01-4: same for hands-free.
    SetHandsFree(false);
    // #26 (mic recovery): the device is gone, but the audio captured so far
    // is still worth transcribing. Signal the loss first (the user must know
    // why the session ended early), then route the partial audio through
    // the same stop-and-transcribe path a max-recording timeout takes
    // (FR-10 no-silent-loss): the partial is treated exactly like a normal
    // session end - delivered when it is long enough, honestly discarded
    // (too short / STT failure) when it is not, streaming tail discipline
    // included - so the status below never claims a keep the outcome can
    // contradict. The device is
    // left uninitialized-but-recoverable; the NEXT press retries Start()
    // through BeginCapture's Reinitialize() seam, which re-enumerates and
    // re-opens whatever microphone exists by then.
    EmitError(ErrorCode::MicLost, "microphone was lost or unplugged mid-dictation");
    const State state = CurrentState(fsm_);
    if (state == State::CAPTURING) {
        // CAPTURING implies speech was detected, so the partial recording
        // is worth transcribing. StopAndTranscribe owns the rest: it stops
        // the capture, drives the FSM (TIMEOUT from CAPTURING), keeps the
        // command-mode/hands-free cleanup invariants, and injects the text.
        StopAndTranscribe(clock_.NowMs(), true);
        sink_.OnStatus("microphone lost mid-dictation; attempted to keep the partial audio");
        return;
    }
    // ARMED: no speech was detected yet, so there is nothing worth keeping -
    // discard like every other armed session end. R01-2: a stale
    // command-mode flag would hijack the NEXT dictation into an LLM edit.
    ClearCommandMode();
    RequestCancel();
    // Issue #47: the shared session-end capture step (classic Stop() or a
    // return to rolling mode), pre-roll state included.
    EndSessionCapture();
    if (state == State::ARMED || state == State::CAPTURING || state == State::TRANSCRIBING) {
        fsm_.TriggerEvent(Trigger::CANCEL);
    }
    sink_.OnStatus("dictation discarded: microphone lost");
}

void DictationEngine::Tick() {
    // Issue #31: Tick's decisions (streaming commit, silence and
    // max-recording timeouts) must see the freshest audio, so the drain
    // opens the tick. Run() and ProcessOne() also drain before an event is
    // handled; this one covers audio that arrived while that handling ran
    // (and keeps a caller-driven Tick current).
    DrainCaptureAudio();
    const std::int64_t now = clock_.NowMs();
    const State state = CurrentState(fsm_);
    if (!IsCapturingLike(state)) {
        // Issue #47: between sessions is where the pre-roll lives. Keep the
        // rolling capture in step with the settings - open the mic at IDLE
        // (the "stays open" indicator rides the closed->open transition),
        // close it when the pre-roll is off or dictation is paused, and
        // rate-limit reopen attempts after a failure. The disabled path is
        // a flag check; nothing here runs while a session is active.
        ManageRollingCapture();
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
        // Issue #25: a PttRelease armed the tail window - the mic stays hot
        // until the deadline passes, then the session ends exactly like a
        // plain release. Streaming commits keep running inside the window
        // (the tail claim in StopAndTranscribe stays disjoint, R21-1); the
        // hands-free and max-recording checks below wait it out - the
        // window is bounded by the 0-500 ms schema clamp.
        if (hangover_deadline_ms_ > 0) {
            if (now >= hangover_deadline_ms_) {
                // Pass the RELEASE timestamp, not the deadline: the
                // min_hold_ms gate below must measure the user's key hold
                // (W01-3), not hold + tail window.
                StopAndTranscribe(hangover_release_ms_, false);
            }
            return;
        }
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
