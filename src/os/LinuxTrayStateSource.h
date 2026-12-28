#pragma once

// The daemon-side state feed for the tray (issue #84) - Xlib-free, D-Bus-free.
//
// The hook points in src/main.cpp's Linux block report what the daemon
// already observes - the pause flag (startup snapshot, SIGHUP reload), every
// FSM transition (capture start/stop, transcription start/end), engine errors
// and produced dictations - and TrayStateTracker reduces them to one
// TrayState, delivering a snapshot only when it changed. The sink is the seam
// the D-Bus connection wrapper plugs into; with no sink (no tray) every hook
// is bookkeeping only and nothing is delivered.

#include "core/DictationFSM.h"
#include "core/ErrorCode.h"
#include "os/LinuxTrayModel.h"

#include <memory>
#include <mutex>
#include <string>

namespace lwf::tray {

// The Error detail for a daemon that started degraded (no model, no hotkey,
// no capture): a fixed word, like the ErrorCode names.
constexpr char kDegradedDetail[] = "degraded";

// What the tray shows, in full. `detail` is the Error state's reason label
// from a fixed vocabulary (an ErrorCode name, or kDegradedDetail for the
// startup readiness verdict) - never the engine's free-text detail, which can
// carry paths. MakeTrayView does not render it; sinks may log it.
struct TraySnapshot {
    TrayState state = TrayState::Idle;
    bool dictation_enabled = true;  // the pause flag behind the menu row, independent of state
    std::string detail;
};

class TrayStateSink {
public:
    virtual ~TrayStateSink() = default;

    // Called whenever the reduced snapshot changed. It runs synchronously on
    // whichever thread changed an input - the engine worker for FSM
    // transitions, errors and results; the main thread for the pause flag and
    // the startup verdict - while the tracker's lock is held. A sink must
    // therefore return quickly (a blocking D-Bus call here stalls dictation:
    // hand off to a worker the way LinuxNotifier does) and must not call back
    // into the tracker. A mutating call made from inside OnTrayState of the
    // same tracker is logged and dropped as a whole (the tracker keeps the
    // state the sink was given); Current() answers under the lock already
    // held. Nothing deadlocks. The snapshot is passed BY VALUE (a cheap
    // struct) so a sink can keep it without holding a reference into the
    // tracker.
    virtual void OnTrayState(TraySnapshot snapshot) = 0;
};

// The explicit "no tray" sink: a tracker wired to it stays truthful and
// every emission is discarded.
class NullTrayStateSink final : public TrayStateSink {
public:
    void OnTrayState(TraySnapshot) override {}
};

// Pure reducer. Precedence, highest first: Error > Paused > Transcribing >
// Listening > Idle. A latched error therefore outranks an active session and
// the pause flag; the pause flag outranks an open capture (the engine cancels
// a session the moment it is paused); an open capture without transcription
// is Listening; anything else is Idle.
TrayState ReduceTrayState(bool dictation_enabled, bool mic_open, bool transcribing,
                          bool error_active);

class TrayStateTracker {
public:
    // `sink` may be null (no tray): the tracker still reduces, so Current()
    // stays truthful. A non-null sink receives the initial snapshot once.
    explicit TrayStateTracker(std::shared_ptr<TrayStateSink> sink = nullptr,
                              bool dictation_enabled = true);

    // Attaches (or, with null, detaches) a sink - for a sink that can only be
    // built after the engine exists. A newly attached sink receives the
    // current snapshot, so late wiring never leaves the tray blank.
    void SetSink(std::shared_ptr<TrayStateSink> sink);

    // The pause flag: the startup snapshot, every SIGHUP reload and the tray
    // menu's own Pause/Resume row.
    void SetDictationEnabled(bool enabled);

    // Every FSM transition. ARMED and CAPTURING mean the capture is open for
    // a session (Listening); TRANSCRIBING, POSTPROCESSING and EMITTING mean
    // the engine is finishing the utterance (Transcribing) - the same two
    // state groups the engine itself distinguishes. A transition into a
    // capturing state opens a new attempt and clears a latched error; a
    // capture closing never does, because the engine reports an error BEFORE
    // it fails the FSM back to IDLE.
    void OnFsmState(State state);

    // Latches Error with the error's fixed code name as the reason label
    // (see TraySnapshot::detail). Typed on purpose: the engine's free-text
    // detail never reaches the tracker, so it cannot leak into the tray.
    void OnError(ErrorCode code);

    // Latches Error for a daemon that started degraded (no model, no hotkey,
    // no capture); the label is kDegradedDetail.
    void OnDegraded();

    // Drops a latched startup-degraded error and nothing else: called when a
    // condition that made the daemon degraded has been repaired in place (a
    // hotkey backend that appears on a later reload). An error raised by the
    // engine stays latched until the next attempt, as before.
    void ClearDegraded();

    // A dictation produced a transcript: the attempt succeeded, so a latched
    // error is cleared. Needed for the Retry path, which re-transcribes
    // without touching the FSM.
    void OnDictationResult();

    TraySnapshot Current() const;

private:
    // The current inputs reduced to a snapshot. Caller holds mutex_.
    TraySnapshot SnapshotLocked() const;

    // Delivers the snapshot when it differs from the last one delivered.
    // Caller holds mutex_.
    void ReduceAndEmit();

    // True, with an error logged, when the calling thread is inside
    // DeliverLocked() of this tracker: it then already holds mutex_, so a
    // mutating member must return at once instead of locking again (the
    // mutex is not recursive). Called before the lock, by every member.
    bool ReentrantCall() const;

    // Hands `snapshot` to sink_ under the re-entrancy guard. Caller holds
    // mutex_ and is not itself a re-entrant call.
    void DeliverLocked(const TraySnapshot& snapshot);

    mutable std::mutex mutex_;
    std::shared_ptr<TrayStateSink> sink_;
    bool dictation_enabled_;
    bool mic_open_ = false;
    bool transcribing_ = false;
    bool error_active_ = false;
    std::string error_detail_;
    TraySnapshot delivered_;  // the dedup baseline: the last snapshot handed to a sink
};

}  // namespace lwf::tray
