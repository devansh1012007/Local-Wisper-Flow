#pragma once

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

class DictationEngine final : public IAudioChunkSink {
public:
    DictationEngine(IAudioCapture& capture, IVadProvider* vad, IInferenceProvider& stt,
                    TextPipeline& pipeline, ITextInjector& injector, DictationFSM& fsm,
                    const IClock& clock, IEngineSink& sink, const EngineSettings& settings);
    ~DictationEngine() override;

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

    void OnAudioChunk(const float* samples, std::size_t frame_count) override;
    float AudioLevel() const noexcept;

    void SetHandsFree(bool enabled);
    // Read-only view of the hands-free session flag, so callers (and tests)
    // can pin that session-abort paths leave no stale flag behind.
    bool HandsFree() const noexcept;
    void SetCommandController(CommandModeController* controller);
    void SetToneFeedback(IToneFeedback* tones);
    std::string LastText() const;
    std::size_t StreamedSegments() const;

private:
    void HandleEvent(const EngineEvent& event);
    void HandlePress(const EngineEvent& event);
    void HandleRelease(const EngineEvent& event);
    void HandleToggle(const EngineEvent& event);
    void HandleCancel();
    void BeginCapture(std::int64_t now_ms);
    void StopAndTranscribe(std::int64_t now_ms, bool timeout_fired);
    void HandleCommandMode(const EngineEvent& event);
    void HandlePasteLast();
    void EmitError(ErrorCode code, const std::string& detail);
    void PlayTone(const ToneGenerator::ToneSpec& spec);
    void DiscardCapture(const char* reason);
    void ReturnToIdle(const char* status);
    void HandleMicLost();
    // N-5: the device-side half of an engine shutdown - stop the capture,
    // then detach the chunk sink, in that order (once the device is stopped
    // no callback can race the detach). Shared by Stop() and the worker's
    // Quit teardown in Run().
    void TeardownCapture();
    void MaybeCommitStreamingSegment();
    std::vector<float> TakeTail(const EngineSettings& settings);  // requires commit_mutex_ held by the caller
    bool ScoreVadWindows(const float* samples, std::size_t frame_count, bool armed,
                          std::int64_t raw_base, SpeechSpan& observed_span);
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
    // IB-33 (#33): drop the session tone window from the head of a pcm slice
    // handed toward STT, clamped to the slice length.
    std::vector<float> TrimToneWindowHead(const std::vector<float>& pcm) const;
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
    // where the audio thread is known quiet (after capture_.Stop()) or
    // under commit_mutex_, which serializes the audio thread's span merges.
    SpeechSpan SpeechSpanSnapshot() const;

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

    EventQueue<EngineEvent> queue_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancel_requested_{false};
    std::atomic<bool> speech_started_{false};
    std::atomic<bool> hands_free_{false};
    std::atomic<bool> in_command_mode_{false};
    std::atomic<float> audio_level_{0.0f};
    // #32: true once any chunk of the current session carried a sample above
    // kVadAmplitudeFloor (the null-VAD energy bar). Written on the audio
    // thread where that chunk's peak is already computed, reset in
    // BeginCapture(), read by HandleRelease's vad-never-fires fallback.
    std::atomic<bool> audio_energy_{false};
    std::atomic<std::int64_t> total_samples_{0};
    std::atomic<std::int64_t> silence_start_samples_{-1};
    std::atomic<std::int64_t> committed_samples_{0};
    std::atomic<bool> speech_seen_{false};
    // R06-3/R01-3/R20-3/R28-3: written on the audio thread, read on the
    // worker/test thread - atomics like the sibling counters above.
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
    // IB-33 (#33): audio-thread consumption budget mirroring the window -
    // the first tone-window samples of the session are dropped before VAD
    // scoring so the beep cannot trip onset detection.
    std::atomic<std::int64_t> tone_skip_samples_{0};
    // Issue #51: the session's speech span in raw recorded sample space -
    // the first sample of the first speech window and the end of the last
    // one (-1 = no speech window scored yet). Written on the audio thread
    // inside the commit_mutex_ block of OnAudioChunk (merged there so the
    // pair can never tear against the streaming commit's reads), reset in
    // BeginCapture(), read by the STT egress points.
    std::atomic<std::int64_t> first_speech_sample_{-1};
    std::atomic<std::int64_t> last_speech_end_sample_{-1};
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
    // above - it snapshots the audio-thread counter total_samples_ at the
    // release; BeginCapture() and the session end reset it.
    std::int64_t hangover_release_samples_ = -1;

    // R21-1: serializes the streaming-commit check-then-act (worker + any
    // concurrent Tick thread) with the audio thread's speech/silence marker
    // updates and with StopAndTranscribe()'s tail claim, so one pause can
    // never commit twice and segment + tail stay disjoint.
    std::mutex commit_mutex_;
    // R20-1: the audio thread delivers arbitrary frame counts; the VAD
    // contract is fixed-size windows. Frames that do not fill a window yet
    // wait here (guarded - the worker resets it in BeginCapture()).
    // Issue #51: vad_leftover_start_ carries the raw recorded index of the
    // leftover's first sample so every popped window knows its raw span.
    std::mutex vad_mutex_;
    std::vector<float> vad_leftover_;
    std::int64_t vad_leftover_start_ = 0;
    static constexpr std::size_t kVadWindowSamples = 512;

    mutable std::mutex text_mutex_;
    std::string last_text_;
};
