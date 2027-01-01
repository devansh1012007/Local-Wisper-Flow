#pragma once

#include "core/EngineTypes.h"

#include <atomic>
#include <chrono>
#include <mutex>

namespace lwf {

// Exact user-facing notification shown when a dictation hotkey is pressed
// while models are unloaded in sleep mode.
inline constexpr const char* kWakeNotificationMessage =
    "model waking up from sleep, wait for 2 mins";

enum class SleepState : int {
    Awake = 0,
    Sleeping = 1,
    Waking = 2,
};

enum class WakeTriggerResult {
    NotSleeping,    // models are already loaded; handle the event normally
    StartedWaking,  // transitioned Sleeping -> Waking; caller must notify & reload
    AlreadyWaking,  // reload is already in flight; caller may rate-limit notify & drop event
};

// Returns true for hotkey / trigger events that would start transcription or
// require loaded speech/cleanup models.
inline bool IsSessionStartingEvent(EngineEventType type) {
    return type == EngineEventType::PttPress || type == EngineEventType::Toggle ||
           type == EngineEventType::CommandMode || type == EngineEventType::Retry;
}

// Thread-safe coordinator for sleep mode (models unloaded to free RAM/VRAM)
// and wake-on-hotkey (asynchronous model reload with deduplicated notifications).
class ModelSleepController {
public:
    SleepState State() const {
        return static_cast<SleepState>(state_.load(std::memory_order_acquire));
    }

    bool IsSleepingOrWaking() const {
        return State() != SleepState::Awake;
    }

    // Transitions Awake -> Sleeping. Returns false if already sleeping or waking.
    bool EnterSleep() {
        int expected = static_cast<int>(SleepState::Awake);
        return state_.compare_exchange_strong(expected, static_cast<int>(SleepState::Sleeping),
                                              std::memory_order_acq_rel);
    }

    // Called when a session-starting hotkey arrives. Atomically transitions
    // Sleeping -> Waking so only one wake thread is ever launched.
    WakeTriggerResult TriggerWakeOnHotkey() {
        int expected = static_cast<int>(SleepState::Sleeping);
        if (state_.compare_exchange_strong(expected, static_cast<int>(SleepState::Waking),
                                           std::memory_order_acq_rel)) {
            return WakeTriggerResult::StartedWaking;
        }
        if (expected == static_cast<int>(SleepState::Waking)) {
            return WakeTriggerResult::AlreadyWaking;
        }
        return WakeTriggerResult::NotSleeping;
    }

    // Called by the wake worker when model reload finishes. On failure,
    // returns to Sleeping so a subsequent hotkey press can retry loading.
    void CompleteWake(bool loaded_ok) {
        const SleepState next = loaded_ok ? SleepState::Awake : SleepState::Sleeping;
        state_.store(static_cast<int>(next), std::memory_order_release);
    }

    // Rate-limits repeated "already waking" notifications while reload runs.
    bool ShouldEmitRepeatWakeNotice(std::chrono::steady_clock::time_point now,
                                    std::chrono::milliseconds min_interval =
                                        std::chrono::milliseconds(3000)) {
        std::lock_guard<std::mutex> lock(notice_mutex_);
        if (has_last_notice_ && (now - last_notice_) < min_interval) {
            return false;
        }
        last_notice_ = now;
        has_last_notice_ = true;
        return true;
    }

    void RecordWakeNotice(std::chrono::steady_clock::time_point now) {
        std::lock_guard<std::mutex> lock(notice_mutex_);
        last_notice_ = now;
        has_last_notice_ = true;
    }

private:
    std::atomic<int> state_{static_cast<int>(SleepState::Awake)};
    std::mutex notice_mutex_;
    bool has_last_notice_ = false;
    std::chrono::steady_clock::time_point last_notice_{};
};

}  // namespace lwf
