#include "os/LinuxTrayStateSource.h"

#include "core/Log.h"

namespace lwf::tray {

namespace {

// The two FSM groups the tray distinguishes, mirroring the engine's own
// IsCapturingLike / IsBusyFinishing (src/core/DictationEngine.cpp keeps them
// file-local). IDLE is neither.
bool CaptureOpen(State state) {
    return state == State::ARMED || state == State::CAPTURING;
}

bool Finishing(State state) {
    return state == State::TRANSCRIBING || state == State::POSTPROCESSING ||
           state == State::EMITTING;
}

// The tracker's mutex is not recursive, so a sink that called back into the
// tracker would deadlock the thread that owns it (the engine worker or the
// main loop). The guard makes that a logged, dropped call instead: it names
// the tracker currently delivering on this thread, which is exactly the one
// a re-entrant call would lock again. Thread-local, so a sink delivering on
// another thread (its own worker) is not affected.
thread_local const TrayStateTracker* g_delivering_to_sink = nullptr;

class SinkCallGuard {
public:
    explicit SinkCallGuard(const TrayStateTracker* tracker) : previous_(g_delivering_to_sink) {
        g_delivering_to_sink = tracker;
    }
    ~SinkCallGuard() { g_delivering_to_sink = previous_; }
    SinkCallGuard(const SinkCallGuard&) = delete;
    SinkCallGuard& operator=(const SinkCallGuard&) = delete;

private:
    const TrayStateTracker* previous_;
};

}  // namespace

TrayState ReduceTrayState(bool dictation_enabled, bool mic_open, bool transcribing,
                          bool error_active) {
    if (error_active) {
        return TrayState::Error;
    }
    if (!dictation_enabled) {
        return TrayState::Paused;
    }
    if (transcribing) {
        return TrayState::Transcribing;
    }
    if (mic_open) {
        return TrayState::Listening;
    }
    return TrayState::Idle;
}

TrayStateTracker::TrayStateTracker(std::shared_ptr<TrayStateSink> sink, bool dictation_enabled)
    : sink_(std::move(sink)), dictation_enabled_(dictation_enabled) {
    // The initial snapshot is the dedup baseline; a sink attached at
    // construction receives it once so the tray never starts blank.
    delivered_ = SnapshotLocked();
    if (sink_ != nullptr) {
        DeliverLocked(delivered_);
    }
}

void TrayStateTracker::SetSink(std::shared_ptr<TrayStateSink> sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
    if (sink_ != nullptr) {
        DeliverLocked(delivered_);
    }
}

void TrayStateTracker::SetDictationEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    dictation_enabled_ = enabled;
    ReduceAndEmit();
}

void TrayStateTracker::OnFsmState(State state) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool capture_open = CaptureOpen(state);
    if (capture_open && !mic_open_) {
        // A new attempt begins: whatever went wrong before is history until
        // it happens again.
        error_active_ = false;
        error_detail_.clear();
    }
    mic_open_ = capture_open;
    transcribing_ = Finishing(state);
    ReduceAndEmit();
}

void TrayStateTracker::OnError(ErrorCode code) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_active_ = true;
    error_detail_ = ToString(code);
    ReduceAndEmit();
}

void TrayStateTracker::OnDegraded() {
    std::lock_guard<std::mutex> lock(mutex_);
    error_active_ = true;
    error_detail_ = kDegradedDetail;
    ReduceAndEmit();
}

void TrayStateTracker::ClearDegraded() {
    std::lock_guard<std::mutex> lock(mutex_);
    // Only the startup verdict is repairable in place. An engine error
    // (any other detail) keeps its latch until the next attempt or result.
    if (!error_active_ || error_detail_ != kDegradedDetail) {
        return;
    }
    error_active_ = false;
    error_detail_.clear();
    ReduceAndEmit();
}

void TrayStateTracker::OnDictationResult() {
    std::lock_guard<std::mutex> lock(mutex_);
    error_active_ = false;
    error_detail_.clear();
    ReduceAndEmit();
}

TraySnapshot TrayStateTracker::Current() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return SnapshotLocked();
}

TraySnapshot TrayStateTracker::SnapshotLocked() const {
    TraySnapshot snapshot;
    snapshot.state = ReduceTrayState(dictation_enabled_, mic_open_, transcribing_, error_active_);
    snapshot.dictation_enabled = dictation_enabled_;
    snapshot.detail = error_active_ ? error_detail_ : std::string();
    return snapshot;
}

void TrayStateTracker::ReduceAndEmit() {
    const TraySnapshot snapshot = SnapshotLocked();
    if (snapshot.state == delivered_.state &&
        snapshot.dictation_enabled == delivered_.dictation_enabled &&
        snapshot.detail == delivered_.detail) {
        return;
    }
    delivered_ = snapshot;
    if (sink_ != nullptr) {
        DeliverLocked(delivered_);
    }
}

void TrayStateTracker::DeliverLocked(const TraySnapshot& snapshot) {
    if (g_delivering_to_sink == this) {
        // The sink called back into the tracker while it was being delivered
        // to on this thread. Waiting for the lock again would deadlock, so
        // the call is dropped; the state change itself was applied before
        // delivery and is the baseline for the next emission.
        lwf::Log::Error("tray: a sink re-entered the tray state tracker; the nested "
                        "delivery was dropped");
        return;
    }
    SinkCallGuard guard(this);
    sink_->OnTrayState(snapshot);
}

}  // namespace lwf::tray
