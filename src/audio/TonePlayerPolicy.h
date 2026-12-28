#pragma once

// Issue #34 seam (2026-12-28): TonePlayer's worker used to park on the
// playback device's done condition with no stop predicate, no timeout and
// no device-loss handling - a device that stopped pulling data blocked the
// worker forever, and Shutdown() then hung on the join. The decisions that
// fix that are pure state, so they live in this header: TonePlayer.cpp
// (miniaudio, compiled only into the FULL build) applies them, and the
// light build and lwf_tests compile this header standalone and pin the
// behaviour directly.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <vector>

namespace ToneGenerator {

// Playback delivery slack added to a tone's own duration when bounding the
// worker's device wait. A healthy device consumes a tone in about its own
// duration; a tone still unfinished after duration + slack means the device
// stopped pulling data (some backends die without ever posting the stop
// notification - miniaudio documents this for at least one BSD variant).
constexpr int kToneDeviceWaitSlackMs = 500;

// Upper bound for the device wait of one tone, in milliseconds.
inline int ToneWaitTimeoutMs(int tone_duration_ms) {
    return (tone_duration_ms > 0 ? tone_duration_ms : 0) + kToneDeviceWaitSlackMs;
}

// Wake decision for the device wait. The old code woke only when the tone
// was consumed; the fix also wakes on device loss and shutdown. (The issue
// phrases the stop predicate as "!running_" - the wait is on the device
// state, whose lock is not the player mutex guarding running_, so the
// player instead mirrors "Shutdown() is in flight" as stop_requested,
// set under the device lock before the join.)
//   playback_done - the device consumed the previous tone (normal wake)
//   device_lost   - the playback device posted a stop notification
//   shutdown      - Shutdown() was called; the worker must exit now
inline bool ToneWaitShouldWake(bool playback_done, bool device_lost, bool shutdown) {
    return playback_done || device_lost || shutdown;
}

// The portable half of the player's per-device state: the sample queue the
// data callback drains plus the flags that unblock the worker. TonePlayer's
// miniaudio DeviceState derives from this so the wait below is the exact
// code the real worker runs.
struct ToneDeviceSharedState {
    std::mutex mutex;
    std::condition_variable done_cv;
    std::vector<float> active;
    std::size_t position = 0;
    // Set by the device's stop notification callback (audio thread) and by
    // a stalled bounded wait; read by the worker. Atomics so the audio-side
    // setter needs no lock beyond the brief critical section below.
    std::atomic<bool> device_lost{false};
    // Mirrors the issue's "include !running_ in the wait": set by
    // Shutdown() under the device lock before the join, so the wait cannot
    // outlive a shutdown (reading the player's running_ here would race
    // the player mutex; this is the device-side stop predicate).
    std::atomic<bool> stop_requested{false};
};

enum class ToneWaitOutcome {
    Ready,          // previous tone consumed - safe to enqueue the next one
    DeviceStalled,  // device lost or stopped pulling data - drop the tone
    Shutdown,       // Shutdown() in flight - exit the worker now
};

// The per-tone device wait (the old hang site): bounded by the tone's own
// duration plus slack, and woken by consumption, device loss or shutdown.
// It can never block unbounded, so Shutdown() can always join the worker.
inline ToneWaitOutcome AwaitDeviceReady(ToneDeviceSharedState& device, int tone_duration_ms) {
    const auto budget = std::chrono::milliseconds(ToneWaitTimeoutMs(tone_duration_ms));
    std::unique_lock<std::mutex> lock(device.mutex);
    const bool completed = device.done_cv.wait_for(lock, budget, [&device] {
        return ToneWaitShouldWake(device.active.empty(),
                                  device.device_lost.load(),
                                  device.stop_requested.load());
    });
    if (device.stop_requested.load()) {
        return ToneWaitOutcome::Shutdown;
    }
    if (device.device_lost.load() || !completed) {
        return ToneWaitOutcome::DeviceStalled;
    }
    return ToneWaitOutcome::Ready;
}

// Device-loss recovery bookkeeping for the worker. After a loss the dead
// device object must be torn down and re-created before the next tone can
// play; exactly one re-creation attempt is granted per queued tone so a
// permanently absent output device can never spin the worker in a tight
// loop - each queued tone gets one try, the next tone gets the next one.
class ToneDeviceRecovery {
public:
    // A stop notification (or a stalled bounded wait) marks the device
    // dead: it must not be touched again except by the worker's teardown.
    void MarkDeviceLost() {
        lost_ = true;
        torn_down_ = false;
    }

    bool DeviceLost() const { return lost_; }

    // True while the dead device object still needs the worker's teardown
    // (exactly once per loss - a failed re-create attempt does not redo it).
    bool NeedsTeardown() const { return lost_ && !torn_down_; }

    void MarkTornDown() { torn_down_ = true; }

    // One re-creation attempt per tone: true the first time it is asked
    // after a BeginTone(), false until the next tone.
    bool ShouldAttemptRecreate() {
        if (!recreate_attempted_) {
            recreate_attempted_ = true;
            return true;
        }
        return false;
    }

    void BeginTone() { recreate_attempted_ = false; }

    void MarkRecreated() {
        lost_ = false;
        torn_down_ = false;
        recreate_attempted_ = false;
    }

private:
    bool lost_ = false;
    bool torn_down_ = false;
    bool recreate_attempted_ = false;
};

}  // namespace ToneGenerator
