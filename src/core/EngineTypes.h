#pragma once

#include <cstdint>

enum class EngineEventType {
    PttPress,
    PttRelease,
    Toggle,
    Cancel,
    CommandMode,
    PasteLast,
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
    // Issue #47: opt-in pre-roll buffer. When true the engine keeps the
    // capture device open BETWEEN dictations (rolling capture) and feeds the
    // last preroll_ms of audio into an in-memory ring; the snapshot is
    // prepended to the next session's audio so speech that starts as the key
    // goes down survives (the first word is never lost). Off by default - the
    // classic flow stops the mic at each session end. Default and clamp range
    // mirror the schema rows (SettingsStore.cpp: preroll_enabled, Bool,
    // default false; preroll_ms, Int, default 350, range 0-1000).
    bool preroll_enabled = false;
    // Issue #47: pre-roll window kept in memory, in milliseconds. 0 disables
    // the window (no ring is kept) even with preroll_enabled true. The ring
    // lives only in engine memory - pre-roll audio is never written to disk
    // and never VAD-scored (it only feeds STT; it cannot arm the FSM).
    int preroll_ms = 350;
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
