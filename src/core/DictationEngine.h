#pragma once

#include "audio/Dsp.h"
#include "audio/PreRollBuffer.h"
#include "core/DictationFSM.h"
#include "core/EngineTypes.h"
#include "core/EventQueue.h"
#include "core/IAudioCapture.h"
#include "core/IEngineSink.h"
#include "core/IInferenceProvider.h"
#include "core/ITextInjector.h"
#include "core/IVadProvider.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class IClock;
class TextPipeline;
class CommandModeController;
class IToneFeedback;
class StreamingDictator;

namespace ToneGenerator {
struct ToneSpec;
}

class DictationEngine final {
public:
    DictationEngine(IAudioCapture& capture, IVadProvider* vad, IInferenceProvider& stt,
                    TextPipeline& pipeline, ITextInjector& injector, DictationFSM& fsm,
                    const IClock& clock, IEngineSink& sink, const EngineSettings& settings);
    ~DictationEngine();

    DictationEngine(const DictationEngine&) = delete;
    DictationEngine& operator=(const DictationEngine&) = delete;

    // Lifecycle (N-5): Start() spawns the worker loop, Stop() joins it and
    // releases the capture device. Both shutdown paths converge on the same
    // stopped state: a Quit event (PostEvent) ends the worker's Run() loop
    // and the worker itself closes the queue, stops the capture and detaches
    // the chunk sink, so Start() after Quit - like Start() after Stop() - is
    // a defined restart (Start() joins the leftover worker, reopens the
    // queue, re-attaches the sink). Neither Stop() nor Quit resets the FSM:
    // after a mid-session shutdown a restart needs the FSM back in IDLE
    // first (a Cancel event does that). Start()/Stop() must be serialized by
    // the caller and must not be called from engine callbacks or the audio
    // thread. Run() is the worker loop itself; a caller-driven ProcessOne()
    // engine never spawns it and treats Quit as an inert event.
    void Start();
    void Stop();
    void Run();

    bool ProcessOne(int timeout_ms);
    void Tick();

    void PostEvent(EngineEventType type);
    void RequestCancel();

    // CR-005: hot-apply settings to a live engine. The copy is mutex-guarded;
    // the worker snapshots it per decision so ticks, thresholds, timeouts and
    // tone volume follow the current settings without a restart.
    void SetSettings(const EngineSettings& settings);

    // Issue #19: live pause switch for callers that toggle dictation_enabled
    // without rebuilding a whole EngineSettings snapshot (the Windows
    // SetEnabled UI command, the Linux daemon reload). Same semantics as
    // SetSettings carrying dictation_enabled: the gate in HandleEvent starts
    // dropping the session-starting events, and a pause landing while a
    // session is active cancels it like the cancel hotkey.
    void SetDictationEnabled(bool enabled);

    // #48 (mic picker): the live mic switch. The Linux daemon's SIGHUP
    // reload pushes a CHANGED mic_device here (the TUI's picker is what
    // writes it), and the engine re-targets its capture at the next
    // BeginCapture() - so the next dictation press runs on the new device
    // without a daemon restart. A switch landing while a session is active
    // stays pending until that session ends (a mid-capture re-open would
    // race the audio callback); BeginCapture only runs while the device is
    // stopped, which is exactly SetDeviceName/Reinitialize's contract.
    // Thread-safe: the daemon main thread calls this while the worker may
    // be mid-session; the pending value is mutex-guarded and consumed on
    // the worker thread.
    void SetMicDevice(const std::string& device_name);
    // Issue #49 (one-click VAD calibration): hot-apply the VAD threshold to
    // a live engine. Forwards to the provider when one exists - the very
    // next scored 512-sample window uses the new bar, no restart, no
    // re-construction. A null-VAD engine has no provider threshold to
    // change (the null-VAD amplitude heuristic floor is compile-time), so
    // the call is a no-op there. The daemon's SIGHUP reload calls this after
    // a calibration (or manual) write of vad_threshold; the provider's own
    // SetThreshold serializes against concurrent window scoring.
    void SetVadThreshold(float threshold);

    // Issue #31: the drain observability - the capture-side dropped-frame
    // counter is read by the drain (see DrainCaptureAudio) and surfaces
    // through the log; AudioLevel() reports the peak of the last drained
    // chunk (the drain replaced the audio-callback chunk path, so the level
    // follows the worker's drain cadence, at worst one turn behind).
    float AudioLevel() const noexcept;

    void SetHandsFree(bool enabled);
    // Read-only view of the hands-free session flag, so callers (and tests)
    // can pin that session-abort paths leave no stale flag behind.
    bool HandsFree() const noexcept;
    void SetCommandController(CommandModeController* controller);
    void SetToneFeedback(IToneFeedback* tones);
    std::string LastText() const;
    std::size_t StreamedSegments() const;
    // Issue #53: read-only view of the last-recording holder - true exactly
    // when a failed dictation's clip is held in memory awaiting a Retry.
    // For callers (and tests) that pin the holder lifecycle without
    // transcribing first; the audio itself never leaves the engine.
    bool RetryAvailable() const;

private:
    void HandleEvent(const EngineEvent& event);
    void HandlePress(const EngineEvent& event);
    void HandleRelease(const EngineEvent& event);
    void HandleToggle(const EngineEvent& event);
    void HandleCancel();
    void BeginCapture(std::int64_t now_ms);
    // #48 (mic picker): consumes SetMicDevice's pending request at the top
    // of BeginCapture - see ApplyPendingMicDevice() in the .cpp.
    void ApplyPendingMicDevice();
    void StopAndTranscribe(std::int64_t now_ms, bool timeout_fired);
    void HandleCommandMode(const EngineEvent& event);
    void HandlePasteLast();
    // Issue #53: hold a failed dictation's STT-bound audio in the bounded
    // single-slot last-recording holder and surface the availability.
    void HoldRetryClip(const std::vector<float>& pcm, const EngineSettings& settings);
    // Issue #53: re-transcribe the held clip through the CURRENT provider
    // and deliver the result through the normal pipeline.
    void HandleRetry();
    // Issue #53: the shared report-and-inject tail of StopAndTranscribe and
    // HandleRetry (P0-5 history report, injection, last_text_, delivery
    // signals). Returns true when the text was injected; every false exit
    // has already emitted its honest error.
    bool ReportAndInject(const std::string& raw, const std::string& final_text,
                          const EngineSettings& settings, std::int64_t duration_ms);
    void EmitError(ErrorCode code, const std::string& detail);
    void PlayTone(const ToneGenerator::ToneSpec& spec);
    void DiscardCapture(const char* reason);
    void ReturnToIdle(const char* status);
    void HandleMicLost();
    // Issue #52 (live partial transcript): the streamer-thread half -
    // forwards a committed-segment partial to the sink and latches that the
    // live line is showing (see the .cpp for the ordering argument).
    void EmitPartialTranscript(const std::string& text);
    // Issue #52: the worker-thread half - clears the live partial line;
    // only a session that actually surfaced a partial emits the clear, so
    // one-shot sessions (streaming off) never see a transcript-shaped
    // callback at all.
    void ClearPartialTranscript();
    // N-5: the device-side half of an engine shutdown - stop the capture,
    // then detach the chunk sink, in that order (once the device is stopped
    // no callback can race the detach). Shared by Stop() and the worker's
    // Quit teardown in Run().
    void TeardownCapture();
    void MaybeCommitStreamingSegment();
    std::vector<float> TakeTail(const EngineSettings& settings);  // requires commit_mutex_ held by the caller
    bool ScoreVadWindows(const float* samples, std::size_t frame_count, bool armed,
                          std::int64_t raw_base, SpeechSpan& observed_span);
    // Issue #31: the worker-side drain of the capture's transport ring - the
    // replacement for the old audio-callback entry (OnAudioChunk). Pops the
    // ring into the preallocated drain scratch (one VAD window at a time)
    // and runs ProcessAudioChunk per block; drain_mutex_ serializes the
    // drains (the worker's Run/Tick and any caller-driven ProcessOne) so the
    // ring keeps its single-consumer invariant. Called at the head of every
    // engine turn (Run, ProcessOne, Tick) and once more inside
    // EndSessionCapture to keep issue #25's in-flight tail.
    void DrainCaptureAudio();
    // Issue #31: the old OnAudioChunk body, verbatim semantics, executed on
    // the drain thread instead of the real-time audio callback: level,
    // pre-roll routing, session energy, session accumulation (the engine owns
    // the recording for every session now), tone-window skip, VAD scoring,
    // span anchors, silence markers and FSM speech triggers.
    void ProcessAudioChunk(const float* samples, std::size_t frame_count);
    // Issue #22 helpers: the 512-sample reassembly is shared by the VAD and
    // the null-VAD paths so both count windows in one unit, and the ratio
    // helper keeps the streaming-segment and StopAndTranscribe call sites
    // on the same computation. Issue #51 adds the raw_base/observed_span
    // plumbing: every staged callback carries the raw recorded index of its
    // first scored sample so each popped window knows its raw position, and
    // the scoring paths report the speech windows they saw for the session
    // span merge in OnAudioChunk.
    void StageVadSamples(const float* samples, std::size_t frame_count, std::int64_t raw_base);
    bool PopVadWindow(std::vector<float>& window, std::int64_t& raw_start);
    void CountAmplitudeWindows(const float* samples, std::size_t frame_count,
                                std::int64_t raw_base, SpeechSpan& observed_span);
    double SpeechWindowRatio() const;
    void ClearCommandMode();
    // Issue #19: the shared enabled->disabled edge action of SetSettings /
    // SetDictationEnabled (posts the pause-cancel).
    void CancelPausedSession();
    EngineSettings SettingsSnapshot() const;
    // IB-33 (#33): the start tone plays while the capture is already open, so
    // on open speakers the beep lands at the head of the session recording.
    // ToneWindowSamples() derives the beep's duration in capture samples from
    // the StartTone spec; non-zero only when the tone actually plays at
    // BeginCapture (sound enabled and a tone feedback attached).
    std::int64_t ToneWindowSamples(const EngineSettings& settings) const;
    // Issue #47: rolling pre-roll management at IDLE (Tick): open the capture
    // in rolling mode when the pre-roll is on, close it when it is off or
    // dictation is paused. Rate-limits reopen attempts after a failure.
    void ManageRollingCapture();
    // Issue #47: open (or confirm) the rolling capture - shared by the Tick
    // manager, BeginCapture's rolling branch and the session-end step. A
    // device lost while rolling (unplugged between sessions) goes through
    // the #26 Reinitialize seam first, mirroring the classic Start()-failure
    // recovery. Worker-thread only.
    enum class RollingOpenResult {
        // The device is rolling (kept open between dictations, chunk sink
        // fed, capture-side recording closed).
        Rolling,
        // BeginRolling() reported no rolling path (the IAudioCapture
        // default - e.g. the Windows degraded fallback and the light
        // build's NullAudioCapture): the caller must keep the classic
        // Start()/Stop() flow, and the ring simply stays empty.
        NoRollingPath,
        // A lost device whose Reinitialize() refused: a press surfaces
        // MicUnavailable exactly like a classic Start() failure.
        Unrecoverable,
    };
    RollingOpenResult OpenRollingCapture();
    // Issue #47: the shared session-end capture step (StopAndTranscribe,
    // DiscardCapture, HandleCancel, HandleMicLost): classic sessions stop the
    // device exactly as before; rolling sessions return to rolling mode.
    void EndSessionCapture();
    // Issue #47: the session audio source - the engine-side buffer for a
    // rolling session (the capture streams without recording while rolling),
    // the capture's recording for a classic session. Worker-thread only.
    std::vector<float> SessionRecording() const;
    // Issue #47: ring feed for between-session chunks (drain thread) - a
    // no-op while the pre-roll is off (no ring exists).
    void FeedPreRoll(const float* samples, std::size_t frame_count);
    // Issue #47: take the pre-roll snapshot (oldest-first, bounded by
    // preroll_ms) and reset the ring for the next session. Worker-thread
    // only (BeginCapture).
    std::vector<float> TakePreRollSnapshot();
    // Issue #47: prepend the session's pre-roll snapshot to STT-bound audio,
    // oldest-first, BEFORE the tone-trimmed session recording. Worker-thread
    // only.
    std::vector<float> PrependPreRoll(std::vector<float> pcm) const;
    // Issue #47: (re)build the pre-roll ring to the current window. Called
    // from the ctor and SetSettings (both non-drain threads); preroll_mutex_
    // serializes against the drain thread's ring writes.
    void RebuildPreRollRing(const EngineSettings& settings);
    // Issue #47 (with #33): arm the stop-tone window mask over the ring feed -
    // the rolling mic is open while the stop tone plays at session end, so
    // without the mask the beep would ride the NEXT session's pre-roll into
    // STT. Mirrors ToneWindowSamples' guards; worker-thread only.
    void ArmPreRollToneMask(const EngineSettings& settings);
    // Issue #51: glue around the pure SttTrimRange (EngineTypes.h) - the raw
    // range of the STT-bound content for the candidate slice [begin, end):
    // the #33 tone-window head drop folded with the #51 speech-span trim
    // when enabled and a span exists. With trimming disabled the result is
    // exactly the legacy trim (tone drop off the session head; later slices
    // untouched), so the disabled path needs no separate branch.
    std::pair<std::int64_t, std::int64_t> SttBoundRange(std::int64_t begin, std::int64_t end,
                                                         const SpeechSpan& span,
                                                         const EngineSettings& settings) const;
    // Issue #51: slice a recording to a raw [begin, end) range with clamps
    // (an over-trimmed range collapses to empty, never inverted).
    static std::vector<float> SlicePcm(const std::vector<float>& pcm, std::int64_t begin,
                                       std::int64_t end);
    // Issue #51: the session speech span snapshot. Safe unclamped only
    // where the drain thread is known quiet (after capture_.Stop()) or
    // under commit_mutex_, which serializes the drain thread's span merges.
    SpeechSpan SpeechSpanSnapshot() const;

    // ---- Issue #50: the local DSP stage (noise suppression + AGC) -----
    // Applied at the very top of OnAudioChunk, before the level meter, the
    // pre-roll ring feed, the session_pcm_ accumulation, the tone-window
    // budget and the VAD window scoring - i.e. before EVERY consumer of the
    // capture stream. Configure/ResetPipe/Flush run on the worker thread at
    // the safe points where the capture device is stopped (classic session
    // boundaries); Process runs on the audio callback thread. The stage
    // keeps the sample count one-to-one (see src/audio/Dsp.h), so every
    // raw-sample-space invariant - the #33 tone budget, the #51 speech
    // span, the streaming commit offsets - keeps holding on the processed
    // stream.
    //
    // #31 interplay: on the current main the whole OnAudioChunk path (DSP
    // included) runs on the audio callback thread. The stage is designed as
    // a self-contained pure callable (no locks, no allocations in steady
    // state) exactly so the #31 rework can move it to the worker with the
    // chunk unmodified; its per-call cost is pinned by bench/lwf_dsp_bench
    // (sub-millisecond per 512-sample callback - see docs/BENCHMARKS.md).
    lwf::dsp::DspStage dsp_;
    // True while the CURRENT session (or the between-session pre-roll feed)
    // is being processed by dsp_. Stored by the worker in BeginCapture from
    // the settings snapshot (before session_capture_open_ flips true),
    // loaded on the audio thread. Settings changes mid-session apply at the
    // next session - the same class as the other EngineSettings consumers.
    std::atomic<bool> dsp_active_{false};

    IAudioCapture& capture_;
    IVadProvider* vad_;
    IInferenceProvider& stt_;
    TextPipeline& pipeline_;
    ITextInjector& injector_;
    DictationFSM& fsm_;
    const IClock& clock_;
    IEngineSink& sink_;
    EngineSettings settings_;  // guarded by settings_mutex_
    mutable std::mutex settings_mutex_;

    // Issue #31: the drain state. drain_mutex_ serializes every
    // DrainCaptureAudio() call (the ring's single-consumer contract) across
    // the worker's Run()/Tick() and a caller-driven ProcessOne(); the
    // scratch is the preallocated per-block buffer the ring pops into; the
    // last-seen drop counter lets the drain log each stall batch once.
    std::mutex drain_mutex_;
    std::vector<float> drain_scratch_;
    std::uint64_t dropped_audio_last_ = 0;

    EventQueue<EngineEvent> queue_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancel_requested_{false};
    std::atomic<bool> speech_started_{false};
    std::atomic<bool> hands_free_{false};
    std::atomic<bool> in_command_mode_{false};
    std::atomic<float> audio_level_{0.0f};
    // #140: true only after consecutive VAD-negative windows exceed both
    // the calibrated RMS floor and minimum sample-duration requirement.
    std::atomic<bool> audio_energy_{false};
    // Consecutive calibrated VAD-negative samples; engine drain-thread only.
    // A window below the RMS floor or successful VAD speech resets the run.
    std::int64_t quiet_energy_samples_ = 0;
    std::atomic<std::int64_t> total_samples_{0};
    std::atomic<std::int64_t> silence_start_samples_{-1};
    std::atomic<std::int64_t> committed_samples_{0};
    std::atomic<bool> speech_seen_{false};
    // R06-3/R01-3/R20-3/R28-3: written on the drain thread (issue #31 -
    // the old audio thread's chunk path), read on the worker/test thread -
    // atomics like the sibling counters above.
    std::atomic<std::int64_t> last_speech_ms_{0};
    // Issue #22: the quiet-speech ratio's numerator and denominator share
    // one unit - 512-sample windows scored. speech_window_count_ is the
    // numerator (windows scored speech: provider windows, or amplitude-
    // floor windows in a null-VAD session); vad_window_count_ the
    // denominator (every window consumed from the reassembly buffer). The
    // partial window left in vad_leftover_ at session end is excluded from
    // both sides on purpose: under 32 ms of audio and outside the numerator
    // too, so the ratio stays unit-pure. Mixing the numerator with device
    // callbacks (the old chunk_count_ denominator) made the ratio depend on
    // the callback size - with 160-frame callbacks it could not exceed
    // 160/512 ~= 0.31, and without a VAD it was always 0.
    std::atomic<std::size_t> vad_window_count_{0};
    std::atomic<std::size_t> speech_window_count_{0};
    // IB-33 (#33): session tone window in capture samples, recorded in
    // BeginCapture right where the start tone plays (zero when no tone
    // played). Read by the head-trim sites (first streamed segment, tail,
    // one-shot transcription buffer).
    std::atomic<std::int64_t> tone_window_samples_{0};
    // IB-33 (#33): drain-thread consumption budget mirroring the window -
    // the first tone-window samples of the session are dropped before VAD
    // scoring so the beep cannot trip onset detection.
    std::atomic<std::int64_t> tone_skip_samples_{0};
    // Issue #51: the session's speech span in raw recorded sample space -
    // the first sample of the first speech window and the end of the last
    // one (-1 = no speech window scored yet). Written on the drain thread
    // inside the commit_mutex_ block of ProcessAudioChunk (merged there so
    // the pair can never tear against the streaming commit's reads), reset
    // in BeginCapture(), read by the STT egress points.
    std::atomic<std::int64_t> first_speech_sample_{-1};
    std::atomic<std::int64_t> last_speech_end_sample_{-1};
    // Issue #52: true while the sink's partial line is showing text. Stored
    // by EmitPartialTranscript on the streamer thread (inside the streamer's
    // locked notification region) and loaded by ClearPartialTranscript on
    // the worker/test thread after RequestCancel() has acquired that same
    // lock - the mutex handoff carries the happens-before, so relaxed
    // ordering is sufficient.
    std::atomic<bool> partial_live_{false};
    std::unique_ptr<StreamingDictator> streamer_;
    CommandModeController* command_ = nullptr;
    IToneFeedback* tones_ = nullptr;

    std::int64_t press_ms_ = 0;
    std::int64_t capture_start_ms_ = 0;
    // Issue #25: wall-clock deadline of the armed release hangover (0 = no
    // window armed). Set by HandleRelease() while CAPTURING, retired by the
    // first session end (Tick() deadline pass, StopAndTranscribe, Cancel,
    // discard, mic loss) and reset by BeginCapture(). Worker-thread only,
    // like press_ms_/capture_start_ms_ - the audio thread never touches it.
    // hangover_release_ms_ is the wall clock of the key release itself: the
    // min_hold_ms gate must measure the user's hold, not hold + tail window.
    std::int64_t hangover_deadline_ms_ = 0;
    std::int64_t hangover_release_ms_ = 0;
    // Issue #25: recorded-sample count at the instant the release armed the
    // tail window (-1 = no window armed this session). StopAndTranscribe()
    // clamps the min_hold_ms gate's recorded contribution to this snapshot
    // so frames delivered inside the hangover window cannot satisfy the gate
    // a hold alone could not (W01-3). Worker-thread only, like the two fields
    // above - it snapshots the drain-thread counter total_samples_ at the
    // release; BeginCapture() and the session end reset it.
    std::int64_t hangover_release_samples_ = -1;

    // R21-1: serializes the streaming-commit check-then-act (worker + any
    // concurrent Tick thread) with the drain thread's speech/silence marker
    // updates and with StopAndTranscribe()'s tail claim, so one pause can
    // never commit twice and segment + tail stay disjoint.
    std::mutex commit_mutex_;
    // R20-1: the real-time side delivers arbitrary frame counts; the VAD
    // contract is fixed-size windows. Frames that do not fill a window yet
    // wait here (guarded - the worker resets it in BeginCapture()).
    // Issue #51: vad_leftover_start_ carries the raw recorded index of the
    // leftover's first sample so every popped window knows its raw span.
    std::mutex vad_mutex_;
    std::vector<float> vad_leftover_;
    std::int64_t vad_leftover_start_ = 0;
    static constexpr std::size_t kVadWindowSamples = 512;

    // Issue #47 (pre-roll): true while a session is open for audio - drained
    // frames with this false are between-session (pre-roll) input and feed
    // the ring; with it true they take the session path. Worker stores
    // (BeginCapture opens it before the capture call, EndSessionCapture
    // closes it after the capture call - and its final drain - so a classic
    // Stop()'s in-flight frames still land through the session path), the
    // drain thread loads with acquire. This - not the FSM state - is the
    // routing signal: while the mic stays open between dictations the FSM
    // sits in IDLE for long stretches while frames keep flowing.
    std::atomic<bool> session_capture_open_{false};
    // Issue #47: true while the capture device is held open in rolling mode
    // (the "mic stays open" state). Worker-thread only: Tick's manager opens
    // and closes it, BeginCapture's rolling branch confirms it, and the
    // session-end step keeps it after a rolling session.
    bool rolling_open_{false};
    // Issue #47: rate limit for the Tick manager's reopen attempts after a
    // failed rolling open (a dead mic is retried at most every 5 s instead
    // of every ~20 ms tick). Worker-thread only.
    std::int64_t rolling_retry_after_ms_{0};
    // Issue #47: the pre-roll ring - the last preroll_ms of audio kept in
    // memory. Exists only while the pre-roll is enabled (RebuildPreRollRing);
    // the drain thread writes (FeedPreRoll), the worker snapshots and swaps
    // (TakePreRollSnapshot / RebuildPreRollRing), both under preroll_mutex_.
    // Never written to disk.
    std::unique_ptr<PreRollBuffer> preroll_ring_;
    std::mutex preroll_mutex_;
    // Issue #47: the current session's pre-roll snapshot (the pre-press
    // audio taken in BeginCapture, prepended to the STT-bound slices).
    // Worker-thread only.
    std::vector<float> preroll_audio_;
    // Issue #47 (with #33): the stop-tone window mask over the ring feed -
    // ArmPreRollToneMask stores the window (non-zero only when the stop tone
    // will actually play), the drain thread's FeedPreRoll consumes it off the
    // first between-session chunks so the beep cannot ride the next session's
    // pre-roll into STT. The fetch_sub residue can go negative exactly like
    // tone_skip_samples_' - the positive guards treat that as exhausted.
    // BeginCapture resets it: the mask is a per-session-end artifact.
    std::atomic<std::int64_t> preroll_tone_skip_samples_{0};
    // Issue #31/#47: THE session recording, for every session - classic ones
    // included (the capture only transports frames now). The drain thread
    // appends under session_pcm_mutex_ (the buffer is cleared and reserved to
    // the max_recording window at BeginCapture, so the appends do not
    // allocate); the worker reads via SessionRecording() (lock order with
    // commit_mutex_ is always commit_mutex_ -> session_pcm_mutex_;
    // ProcessAudioChunk takes them sequentially, never nested).
    std::vector<float> session_pcm_;
    mutable std::mutex session_pcm_mutex_;

    mutable std::mutex text_mutex_;
    std::string last_text_;

    // #48 (mic picker): the pending mic_device switch SetMicDevice stored
    // (daemon main thread) and BeginCapture consumes on the worker thread.
    // Guarded by mic_device_mutex_; mic_device_pending_ is the flag - a
    // device name of "" (the session default) is a legitimate request, so
    // emptiness cannot carry the pending state.
    std::mutex mic_device_mutex_;
    std::string pending_mic_device_;
    bool mic_device_pending_ = false;

    // Issue #53: the in-memory "last recording" holder. Filled only on the
    // SttFailed exit of StopAndTranscribe (audio existed, nothing injected),
    // replaced by the next failed session (single slot), released when a
    // retry transcription completes, and cleared on engine shutdown
    // (TeardownCapture, shared by Stop() and the worker's Quit path) -
    // memory-only, never on disk, never logged. Guarded by its own mutex:
    // filled/drained on the worker (or test) thread, cleared by Stop() on
    // the caller's thread.
    mutable std::mutex retry_mutex_;
    std::vector<float> retry_pcm_;
};
