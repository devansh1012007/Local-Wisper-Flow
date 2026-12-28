#include "os/LinuxTrayStateSource.h"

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
        sink_->OnTrayState(delivered_);
    }
}

void TrayStateTracker::SetSink(std::shared_ptr<TrayStateSink> sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
    if (sink_ != nullptr) {
        sink_->OnTrayState(delivered_);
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

void TrayStateTracker::OnError(const std::string& detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_active_ = true;
    error_detail_ = detail;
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
        sink_->OnTrayState(delivered_);
    }
}

}  // namespace lwf::tray
