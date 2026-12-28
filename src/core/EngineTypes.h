#pragma once

#include <cstdint>
#include <utility>

enum class EngineEventType {
    PttPress,
    PttRelease,
    Toggle,
    Cancel,
    CommandMode,
    PasteLast,
    // Issue #53: re-run transcription of the last failed dictation's audio
    // through the CURRENT provider (the engine re-asks its stt_ reference,
    // which in a full build is the live SttRouter - a provider switch made
    // after the failure applies at retry time) and inject the result through
    // the normal pipeline. Surfaced by the `--trigger retry` socket command.
    Retry,
    Quit,
};

struct EngineEvent {
    EngineEventType type;
    std::int64_t timestamp_ms = 0;
    // Issue #27: set by DictationEngine::PostEvent when a PTT press or
    // release - or, same bug class, a hands-free Toggle or a CommandMode
    // hotkey - was observed while the engine was busy finishing a dictation
    // (TRANSCRIBING/POSTPROCESSING/EMITTING - the whole StopAndTranscribe
    // window). The busy window already answered it at post time (a
    // session-starting hotkey got its visible busy cue), so the handlers
    // drop the stale event instead of acting on it once the session returns
    // to IDLE - a stale hotkey must not start capture over audio that was
    // never recorded.
    bool queued_while_busy = false;
};

struct EngineSettings {
    int min_hold_ms = 250;
    int max_recording_ms = 30000;
    int hands_free_silence_ms = 1500;
    int min_tap_samples = 1600;
    bool quiet_speech_boost = false;
    bool sound_enabled = true;
    double sound_volume = 0.3;
    bool streaming_stt = true;
    int streaming_min_segment_ms = 3000;
    int streaming_pause_ms = 700;
    // Issue #25: milliseconds the mic stays hot AFTER a push-to-talk release
    // before the engine stops the capture and transcribes, so in-flight
    // frames and the utterance's tail (the last syllable) land in the
    // recording instead of being clipped on key release. 0 = the pre-fix
    // immediate stop. Default and clamp range mirror the schema row
    // (SettingsStore.cpp: release_hangover_ms, Int, default 200, range
    // 0-500).
    int release_hangover_ms = 200;
    // W01-2: budget for the command-mode LLM edit, in milliseconds. Default
    // and clamp range mirror the schema row (SettingsStore.cpp:
    // command_timeout_ms, Int, default 8000, range 500-60000). The engine
    // clamps whatever reaches here through ClampCommandTimeoutMs() before
    // handing it to CommandModeController::Run.
    int command_timeout_ms = 8000;
    // W02-2/W03-3: when false, PersonalDictionary::Enforce skips the fuzzy
    // edit-distance-1 pass and only exact replacements/words apply. Plumbed
    // per dictation into TextPipeline::Process. Default true = previous
    // behavior (TextPipeline used to hardcode true).
    bool dictionary_fuzzy = true;
    // W03-4: when true, the engine hands the completed transcript to
    // lwf::Log::Transcript (same text reported to the sink). Text only lands
    // in lwf.log when Log's own global opt-in (SetTranscriptLogging) is also
    // on and the log level is Debug - the engine-side flag alone never
    // writes anything.
    bool debug_log_transcripts = false;
    // Issue #19: the pause switch behind the tray/badge "Enable dictation"
    // toggle (schema row dictation_enabled, default true). The engine is the
    // single gate authority: while false, HandleEvent drops the
    // session-starting events (PttPress/Toggle/CommandMode/PasteLast) so no
    // caller-side gate is needed; PttRelease and Cancel always pass through;
    // and a pause landing mid-session cancels it like the cancel hotkey
    // (SetSettings/SetDictationEnabled post the Cancel on the transition).
    bool dictation_enabled = true;
    bool preroll_enabled = false;
    // Issue #47: pre-roll window kept in memory, in milliseconds. 0 disables
    // the window (no ring is kept) even with preroll_enabled true. The ring
    // lives only in engine memory - pre-roll audio is never written to disk
    // and never VAD-scored (it only feeds STT; it cannot arm the FSM).
    int preroll_ms = 350;
    // Issue #51: trim leading/trailing silence from the STT-bound audio using
    // the recorded per-window VAD speech span with head/tail padding, so
    // lead-in silence and the post-speech tail stop costing STT latency and
    // inviting hallucinations. Default false = opt-in, mirroring the issue's
    // spirit (and quiet_speech_boost's shape). The too-short discard gates
    // and the quiet-speech ratio keep running on the raw recording; only the
    // buffer handed toward STT is sliced.
    bool silence_trim_enabled = false;
    // Issue #51: head/tail padding kept around the speech span, in
    // milliseconds. Default and clamp range mirror the schema row
    // (SettingsStore.cpp: silence_trim_pad_ms, Int, default 150, range
    // 0-500).
    int silence_trim_pad_ms = 150;
    // Issue #50: optional local DSP stage (src/audio/Dsp.h) that runs on the
    // capture stream BEFORE VAD scoring and STT-bound accumulation: spectral
    // noise suppression (overlap-add spectral subtraction with a running
    // noise-floor estimate) plus a slow AGC. Both off by default - the issue
    // asks for benchmarking before enabling (bench/lwf_dsp_bench.cpp). The
    // engine applies the flags per session (BeginCapture snapshot); the
    // Linux daemon's SIGHUP reload pushes the startup snapshot without
    // refreshing these fields, so a restart is required (the same
    // restart-only class as the other engine keys); the Windows GUI's
    // SetSettings rebuild picks them up at the next session.
    bool noise_suppression_enabled = false;
    // Issue #50: suppression strength, 0-100 (overestimation factor and
    // spectral gain floor derive from it - see Dsp.h). Default and clamp
    // range mirror the schema row (noise_suppression_strength).
    int noise_suppression_strength = 60;
    // Issue #50: automatic gain control - slow bounded amplification of
    // quiet speech (gain in [1, 8], never attenuates, silence-safe).
    bool agc_enabled = false;
};

// W01-2: clamp for EngineSettings.command_timeout_ms, kept next to the field
// so the schema range (500..60000) and the engine call site cannot drift.
// Plain comparisons on purpose: EngineTypes.h is included everywhere and
// should not grow an <algorithm> dependency for two compares.
inline int ClampCommandTimeoutMs(int ms) {
    constexpr int kMinCommandTimeoutMs = 500;
    constexpr int kMaxCommandTimeoutMs = 60000;
    return ms < kMinCommandTimeoutMs ? kMinCommandTimeoutMs
                                      : (ms > kMaxCommandTimeoutMs ? kMaxCommandTimeoutMs : ms);
}

// Issue #47: clamp for EngineSettings.preroll_ms, kept next to the field the
// same way ClampCommandTimeoutMs guards command_timeout_ms, so the schema
// range (0..1000) and the engine's ring sizing cannot drift.
inline int ClampPrerollMs(int ms) {
    constexpr int kMinPrerollMs = 0;
    constexpr int kMaxPrerollMs = 1000;
    return ms < kMinPrerollMs ? kMinPrerollMs
                              : (ms > kMaxPrerollMs ? kMaxPrerollMs : ms);
}

// Issue #51: clamp for EngineSettings.silence_trim_pad_ms, same pattern as
// ClampCommandTimeoutMs above (schema range 0..500, no <algorithm> include).
inline int ClampSilenceTrimPadMs(int ms) {
    constexpr int kMaxSilenceTrimPadMs = 500;
    return ms < 0 ? 0 : (ms > kMaxSilenceTrimPadMs ? kMaxSilenceTrimPadMs : ms);
}

// Issue #50: clamp for EngineSettings.noise_suppression_strength, same
// pattern as ClampSilenceTrimPadMs above (schema range 0..100).
inline int ClampNoiseStrength(int strength) {
    constexpr int kMaxNoiseStrength = 100;
    return strength < 0 ? 0 : (strength > kMaxNoiseStrength ? kMaxNoiseStrength : strength);
}

// Issue #51: a session's VAD speech span in raw recorded sample space.
// first_speech_sample is the raw index of the first sample of the first
// 512-sample window the VAD scored speech; last_speech_end_sample is the raw
// index just past the last sample of the LAST such window. Both are -1 while
// no speech window has been scored (#32's rescue sessions stay span-less on
// purpose - their audio never crossed the VAD, so there is no boundary to
// trim at and the whole buffer is kept).
struct SpeechSpan {
    std::int64_t first_speech_sample = -1;
    std::int64_t last_speech_end_sample = -1;

    bool HasSpeech() const {
        return first_speech_sample >= 0 && last_speech_end_sample > first_speech_sample;
    }
};

// Issue #51: the pure slicing math for every STT-bound buffer. The candidate
// slice is the raw range [begin, end); tone_head_drop is the raw count the
// #33 captured start-tone window already excludes from the session head (0
// when no tone played); pad_samples is the head/tail padding in samples.
//
// Rules, in order:
//   1. The tone window bounds the head FIRST (the beep precedes speech, #33
//      ordering): the pad can never reach back into the beep, so a session
//      whose speech starts right after the tone keeps head = the tone drop.
//   2. With a valid speech span, the slice becomes
//      [first - pad, last + pad); without one (#32 rescue / all-silence)
//      only the tone drop applies and the rest of the slice is kept whole.
//   3. Every bound is clamped into [begin, end] - a drop or trim past the
//      slice edge collapses the range to empty at the edge, never to an
//      inverted or out-of-slice range (e.g. a pure-silence tail past the
//      last speech window plus its pad).
//
// Returns the kept raw range; the caller slices the recording with it (all
// offsets stay in raw recorded space, mirroring the tone trim's contract -
// gates and ratios still see the raw audio).
inline std::pair<std::int64_t, std::int64_t> SttTrimRange(std::int64_t begin,
                                                          std::int64_t end,
                                                          const SpeechSpan& span,
                                                          std::int64_t tone_head_drop,
                                                          std::int64_t pad_samples) {
    if (pad_samples < 0) {
        pad_samples = 0;  // a negative pad would cut INTO speech
    }
    // #33 first: the beep sits at the raw head, before any speech.
    std::int64_t kept_begin = begin;
    if (tone_head_drop > kept_begin) {
        kept_begin = tone_head_drop;
    }
    std::int64_t kept_end = end;
    if (span.HasSpeech()) {
        // #51: pad out from the speech boundaries, clamped to the slice.
        const std::int64_t span_begin = span.first_speech_sample - pad_samples;
        if (span_begin > kept_begin) {
            kept_begin = span_begin;
        }
        const std::int64_t span_end = span.last_speech_end_sample + pad_samples;
        if (span_end < kept_end) {
            kept_end = span_end;
        }
    }
    if (kept_begin > end) {
        // The drop consumed the whole slice (also sanitizes a degenerate
        // end < begin input): empty at the slice edge.
        kept_begin = end;
        kept_end = kept_begin;
    } else if (kept_end < kept_begin) {
        // Over-trimmed past the head: empty at the head position, never
        // inverted and never before the slice's own begin.
        kept_end = kept_begin;
    }
    return {kept_begin, kept_end};
}
