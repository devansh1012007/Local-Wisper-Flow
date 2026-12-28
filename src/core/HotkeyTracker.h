#pragma once

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"

#include <cstdint>
#include <limits>
#include <set>
#include <vector>

struct RawKeyEvent {
    std::uint32_t vk = 0;
    bool is_down = false;
    bool injected = false;
    std::int64_t timestamp_ms = 0;
};

struct TrackerResult {
    std::vector<EngineEvent> events;
    bool swallow = false;
    // REV-2 (P1-1 follow-up): true whenever this call reset a chord's state
    // (the fully-matched release of a chord for ANY role, an in-progress
    // chord draining to empty on release, or the stuck-key guard) - not only
    // when a PttRelease event was emitted. X11 adapters key their
    // chord-synthesis reset off this bit: the tracker forgot the chord's
    // keys, so the synthesis must forget its previous-state mask too, or a
    // non-PTT multi-key chord never matches again (the releases of the
    // modifiers are never delivered to re-drive the delta).
    bool chord_reset = false;
};

class HotkeyTracker {
public:
    // The tracker must not synthesize a release before the engine's own
    // max_recording_ms timeout. Keep a bounded grace period for delayed
    // audio/device shutdown and scheduler jitter.
    static int StuckKeyGuardMsForRecording(int max_recording_ms) noexcept {
        constexpr int kMinimumRecordingMs = 1000;
        constexpr int kReleaseGraceMs = 5000;
        const int duration = max_recording_ms < kMinimumRecordingMs
                                 ? kMinimumRecordingMs
                                 : max_recording_ms;
        return duration > std::numeric_limits<int>::max() - kReleaseGraceMs
                   ? std::numeric_limits<int>::max()
                   : duration + kReleaseGraceMs;
    }

    struct Options {
        int double_tap_window_ms = 400;
        int stuck_key_guard_ms = 35000;
        bool avoid_altgr_conflict = true;
    };

    void SetBindings(std::vector<Binding> bindings);
    void SetOptions(const Options& options);
    void SetCancelArmed(bool armed);

    TrackerResult Feed(const RawKeyEvent& event);
    TrackerResult Tick(std::int64_t now_ms);

private:
    struct ChordState {
        bool in_progress = false;
        bool fully_matched = false;
        // R05-1: the last fully-matched press of this chord emitted Toggle
        // (double-tap hands-free). The chord's release (and the stuck-key
        // guard) must not emit PttRelease for it - the engine treats release
        // in ARMED hands-free as stop-and-discard, killing hands-free before
        // any speech.
        bool last_press_toggled = false;
        std::set<std::uint32_t> down_keys;
        std::set<std::uint32_t> swallowed_keys;
        std::int64_t started_ms = 0;
    };

    ChordState* FindChord(std::uint32_t vk);
    void ResetChord(ChordState& chord);
    static EngineEvent MakeEvent(EngineEventType type, std::int64_t timestamp_ms);
    static EngineEventType EventForRole(BindingRole role, std::int64_t now_ms);

    std::vector<Binding> bindings_;
    std::vector<ChordState> chords_;
    Options options_;
    bool cancel_armed_ = false;
    bool ctrl_down_ = false;
    std::int64_t last_press_ms_ = 0;
    bool awaiting_double_tap_ = false;
};
