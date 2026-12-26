// Issue #34 regression pins: TonePlayer used to park its worker on the
// playback device's done condition with no stop predicate, no timeout and
// no device-loss handling - a device that stopped pulling data blocked the
// worker forever, and Shutdown() then hung on the join; device_ready_ was
// never reset after a device loss.
//
// TonePlayer.cpp is miniaudio-dependent and compiles only into the FULL
// build, so the testable halves were extracted into the portable seam
// audio/TonePlayerPolicy.h: the bounded device wait (AwaitDeviceReady -
// the exact function the real worker calls, the miniaudio DeviceState
// derives from the shared state), the wake predicate and the recovery
// state machine. These pins drive that seam directly, including a full
// worker-shape simulation against a fake device that stops pulling data.

#include "audio/TonePlayerPolicy.h"
#include "core/ToneGenerator.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using ToneGenerator::ToneDeviceRecovery;
using ToneGenerator::ToneDeviceSharedState;
using ToneGenerator::ToneSpec;
using ToneGenerator::ToneWaitOutcome;

using namespace std::chrono;
using namespace std::chrono_literals;

// The budget the policy grants a tone's device wait: duration + slack.
constexpr int kSlackMs = ToneGenerator::kToneDeviceWaitSlackMs;

int ElapsedMs(const steady_clock::time_point start) {
    return static_cast<int>(duration_cast<milliseconds>(steady_clock::now() - start).count());
}

// Mirrors the audio-side half of ToneDataCallback: consume the queued
// samples (instantly here - a healthy device) and notify the done
// condition. The stalled pins simply never call it.
void DrainDevice(ToneDeviceSharedState& device) {
    std::lock_guard<std::mutex> lock(device.mutex);
    device.active.clear();
    device.position = 0;
    device.done_cv.notify_all();
}

// Runs AwaitDeviceReady on its own thread so the pins can trigger the wake
// conditions mid-wait the way the audio stop notification and Shutdown()
// do in the real player.
struct WaitProbe {
    ToneDeviceSharedState device;
    std::thread thread;
    ToneWaitOutcome outcome = ToneWaitOutcome::Ready;

    void Start(int tone_duration_ms, std::vector<float> pending) {
        device.active = std::move(pending);
        thread = std::thread([this, tone_duration_ms] {
            outcome = ToneGenerator::AwaitDeviceReady(device, tone_duration_ms);
        });
    }

    void Join() { thread.join(); }
};

}  // namespace

TEST_CASE("wake predicate: tone playback alone no longer owns the wait") {
    // The old predicate woke only on playback_done; every other condition
    // must also wake the worker or Shutdown()/device loss hangs it.
    CHECK(ToneGenerator::ToneWaitShouldWake(/*playback_done=*/false,
                                             /*device_lost=*/false,
                                             /*shutdown=*/false) == false);
    CHECK(ToneGenerator::ToneWaitShouldWake(/*playback_done=*/true,
                                             /*device_lost=*/false,
                                             /*shutdown=*/false) == true);
    CHECK(ToneGenerator::ToneWaitShouldWake(/*playback_done=*/false,
                                             /*device_lost=*/true,
                                             /*shutdown=*/false) == true);
    CHECK(ToneGenerator::ToneWaitShouldWake(/*playback_done=*/false,
                                             /*device_lost=*/false,
                                             /*shutdown=*/true) == true);
    CHECK(ToneGenerator::ToneWaitShouldWake(/*playback_done=*/true,
                                             /*device_lost=*/true,
                                             /*shutdown=*/false) == true);
    CHECK(ToneGenerator::ToneWaitShouldWake(/*playback_done=*/false,
                                             /*device_lost=*/true,
                                             /*shutdown=*/true) == true);
}

TEST_CASE("device wait budget: tone duration plus fixed slack") {
    // A healthy device consumes a tone in about its own duration; the wait
    // budget adds delivery slack. Degenerate durations get the slack floor.
    CHECK(ToneGenerator::ToneWaitTimeoutMs(0) == kSlackMs);
    CHECK(ToneGenerator::ToneWaitTimeoutMs(60) == 60 + kSlackMs);
    CHECK(ToneGenerator::ToneWaitTimeoutMs(1500) == 1500 + kSlackMs);
    CHECK(ToneGenerator::ToneWaitTimeoutMs(-5) == kSlackMs);
}

TEST_CASE("device wait is bounded when the device stops pulling data") {
    // The #34 hang itself: a full buffer nobody drains must time out (the
    // old wait() had no timeout and blocked the worker forever).
    WaitProbe probe;
    const int duration_ms = 30;
    probe.Start(duration_ms, std::vector<float>(480, 0.5f));
    const auto start = steady_clock::now();
    probe.Join();
    const int elapsed_ms = ElapsedMs(start);

    CHECK(probe.outcome == ToneWaitOutcome::DeviceStalled);
    // Returns within the budget (not before the tone could have finished).
    CHECK(elapsed_ms >= duration_ms + kSlackMs - 50);
    CHECK(elapsed_ms < 2 * (duration_ms + kSlackMs));
}

TEST_CASE("device wait wakes immediately on a device loss notification") {
    WaitProbe probe;
    // A long tone: without the loss wake this sits out the whole budget
    // (or forever, in the old code).
    probe.Start(30000, std::vector<float>(480, 0.5f));
    std::this_thread::sleep_for(20ms);

    // The stop-notification half of the fix (ToneStopCallback): flag the
    // loss under the device lock and notify, so no wakeup can be lost.
    {
        std::lock_guard<std::mutex> lock(probe.device.mutex);
        probe.device.device_lost = true;
        probe.device.done_cv.notify_all();
    }
    const auto start = steady_clock::now();
    probe.Join();

    CHECK(probe.outcome == ToneWaitOutcome::DeviceStalled);
    CHECK(ElapsedMs(start) < 1000);
}

TEST_CASE("device wait wakes immediately on shutdown") {
    WaitProbe probe;
    probe.Start(30000, std::vector<float>(480, 0.5f));
    std::this_thread::sleep_for(20ms);

    // The Shutdown() half of the fix: stop_requested + notify before the
    // join, or the worker parked on the device wait never exits.
    {
        std::lock_guard<std::mutex> lock(probe.device.mutex);
        probe.device.stop_requested = true;
        probe.device.done_cv.notify_all();
    }
    const auto start = steady_clock::now();
    probe.Join();

    CHECK(probe.outcome == ToneWaitOutcome::Shutdown);
    CHECK(ElapsedMs(start) < 1000);
}

TEST_CASE("shutdown outranks a stalled device in the wait outcome") {
    WaitProbe probe;
    probe.Start(30000, std::vector<float>(480, 0.5f));
    std::this_thread::sleep_for(20ms);
    {
        std::lock_guard<std::mutex> lock(probe.device.mutex);
        probe.device.device_lost = true;
        probe.device.stop_requested = true;
        probe.device.done_cv.notify_all();
    }
    probe.Join();
    CHECK(probe.outcome == ToneWaitOutcome::Shutdown);
}

TEST_CASE("device wait returns ready when the tone was consumed") {
    ToneDeviceSharedState device;
    device.active = std::vector<float>(1600, 0.25f);
    DrainDevice(device);
    CHECK(ToneGenerator::AwaitDeviceReady(device, 100) == ToneWaitOutcome::Ready);
}

TEST_CASE("recovery: a loss invalidates the device exactly once") {
    ToneDeviceRecovery recovery;
    CHECK(recovery.DeviceLost() == false);
    CHECK(recovery.NeedsTeardown() == false);

    recovery.MarkDeviceLost();
    CHECK(recovery.DeviceLost() == true);
    CHECK(recovery.NeedsTeardown() == true);

    recovery.MarkTornDown();
    CHECK(recovery.NeedsTeardown() == false);

    // A successful re-create closes the loss cycle entirely.
    recovery.MarkRecreated();
    CHECK(recovery.DeviceLost() == false);
    CHECK(recovery.NeedsTeardown() == false);

    // A later loss starts a fresh teardown cycle.
    recovery.MarkDeviceLost();
    CHECK(recovery.NeedsTeardown() == true);
}

TEST_CASE("recovery: exactly one re-create attempt per tone, no tight loop") {
    ToneDeviceRecovery recovery;

    // The very first device creation is also a single attempt.
    CHECK(recovery.ShouldAttemptRecreate() == true);
    CHECK(recovery.ShouldAttemptRecreate() == false);

    // Same tone: still no second attempt (a failing device must not spin).
    CHECK(recovery.ShouldAttemptRecreate() == false);

    // The next tone gets exactly one new attempt.
    recovery.BeginTone();
    CHECK(recovery.ShouldAttemptRecreate() == true);
    CHECK(recovery.ShouldAttemptRecreate() == false);

    // A fresh cycle after a successful re-create grants attempts again.
    recovery.MarkRecreated();
    recovery.BeginTone();
    CHECK(recovery.ShouldAttemptRecreate() == true);
}

namespace {

// The worker-shape simulation: the decision flow of
// TonePlayer::WorkerLoop driven against one fake playback device. The
// create step is toggleable (absent output device) and the drain step is
// pluggable (a healthy device pulls data; a lost one never does).
class FakePlayerWorker {
public:
    explicit FakePlayerWorker(bool create_succeeds)
        : create_succeeds_(create_succeeds) {}

    ~FakePlayerWorker() { Shutdown(); }

    void Play(const ToneSpec& spec) {
        {
            std::lock_guard<std::mutex> lock(player_mutex_);
            if (!running_) {
                running_ = true;
                worker_ = std::thread([this] { WorkerLoop(); });
            }
            queue_.push_back(spec);
        }
        queue_cv_.notify_one();
    }

    // Mirrors TonePlayer::Shutdown: flip running_, wake the queue wait and
    // the device wait, then join - the shape whose absence used to hang.
    void Shutdown() {
        {
            std::lock_guard<std::mutex> lock(player_mutex_);
            if (!running_) {
                return;
            }
            running_ = false;
        }
        queue_cv_.notify_all();
        {
            std::lock_guard<std::mutex> lock(device_.mutex);
            device_.stop_requested = true;
            device_.done_cv.notify_all();
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        std::lock_guard<std::mutex> lock(player_mutex_);
        device_ready_ = false;
    }

    // Mirrors ToneStopCallback: the stop notification flags the loss under
    // the device lock and wakes the worker.
    void NotifyDeviceLost() {
        std::lock_guard<std::mutex> lock(device_.mutex);
        device_.device_lost = true;
        device_.done_cv.notify_all();
    }

    // The fake data callback: consume the whole tone and notify.
    void DrainOnce() { DrainDevice(device_); }

    int create_attempts() const { return create_attempts_; }
    int teardowns() const { return teardowns_; }
    int tones_dropped() const { return tones_dropped_; }
    int tones_enqueued() const { return tones_enqueued_; }

private:
    // Mirrors EnsureDeviceLocked: on success the device is ready (a fresh
    // device carries no loss flag).
    void CreateDeviceLocked() {
        ++create_attempts_;
        if (!create_succeeds_) {
            return;
        }
        std::lock_guard<std::mutex> dlock(device_.mutex);
        device_.active.clear();
        device_.position = 0;
        device_.device_lost = false;
        device_ready_ = true;
    }

    // Mirrors DestroyDeviceLocked: the dead device is torn down; the next
    // creation sees a fresh state.
    void DestroyDeviceLocked() {
        ++teardowns_;
        std::lock_guard<std::mutex> dlock(device_.mutex);
        device_.active.clear();
        device_.position = 0;
        device_ready_ = false;
    }

    void WorkerLoop() {
        for (;;) {
            ToneSpec spec{};
            {
                std::unique_lock<std::mutex> lock(player_mutex_);
                queue_cv_.wait(lock, [this] { return !queue_.empty() || !running_; });
                if (!running_ && queue_.empty()) {
                    return;
                }
                if (queue_.empty()) {
                    continue;
                }
                spec = queue_.front();
                queue_.pop_front();
            }

            {
                std::lock_guard<std::mutex> lock(player_mutex_);
                if (!running_) {
                    return;
                }
                recovery_.BeginTone();
                if (recovery_.NeedsTeardown()) {
                    DestroyDeviceLocked();
                    recovery_.MarkTornDown();
                }
                if (!device_ready_ && recovery_.ShouldAttemptRecreate()) {
                    CreateDeviceLocked();
                    if (device_ready_) {
                        recovery_.MarkRecreated();
                    }
                }
            }
            if (!device_ready_) {
                // Creation failed this tone: drop it; the next queued tone
                // gets the next single attempt.
                ++tones_dropped_;
                continue;
            }

            const std::vector<float> samples =
                ToneGenerator::Generate(16000, spec.frequency_hz, spec.duration_ms, 10, 0.3);
            switch (ToneGenerator::AwaitDeviceReady(device_, spec.duration_ms)) {
                case ToneWaitOutcome::Shutdown: {
                    return;
                }
                case ToneWaitOutcome::DeviceStalled: {
                    std::lock_guard<std::mutex> lock(player_mutex_);
                    recovery_.MarkDeviceLost();
                    device_ready_ = false;
                    ++tones_dropped_;
                    continue;
                }
                case ToneWaitOutcome::Ready: {
                    break;
                }
            }
            {
                std::lock_guard<std::mutex> lock(device_.mutex);
                device_.active = samples;
                device_.position = 0;
            }
            ++tones_enqueued_;
        }
    }

    const bool create_succeeds_;
    ToneDeviceSharedState device_;
    std::thread worker_;
    std::deque<ToneSpec> queue_;
    std::condition_variable queue_cv_;
    mutable std::mutex player_mutex_;
    bool running_ = false;
    bool device_ready_ = false;
    ToneGenerator::ToneDeviceRecovery recovery_;
    std::atomic<int> create_attempts_{0};
    std::atomic<int> teardowns_{0};
    std::atomic<int> tones_dropped_{0};
    std::atomic<int> tones_enqueued_{0};
};

// Waits (bounded) until the condition holds; returns false on timeout.
bool WaitFor(const std::function<bool()>& condition, milliseconds budget) {
    const auto deadline = steady_clock::now() + budget;
    while (!condition()) {
        if (steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

}  // namespace

TEST_CASE("worker shape: healthy device plays queued tones and shuts down") {
    FakePlayerWorker player(/*create_succeeds=*/true);
    // A drain thread stands in for the audio callback pulling data.
    std::atomic<bool> draining{true};
    std::thread drain([&player, &draining] {
        while (draining.load()) {
            player.DrainOnce();
            std::this_thread::sleep_for(5ms);
        }
    });

    player.Play(ToneGenerator::StartTone());
    player.Play(ToneGenerator::ErrorTone());
    player.Play(ToneGenerator::StopTone());
    // All three tones reach the device (each wait finishes once the drain
    // clears the buffer - bounded by the drain period, not by the full
    // tone budget).
    REQUIRE(WaitFor([&player] { return player.tones_enqueued() == 3; }, 5s));
    CHECK(player.tones_dropped() == 0);

    const auto start = steady_clock::now();
    player.Shutdown();
    draining = false;
    drain.join();
    // Shutdown of a healthy player with an empty queue returns promptly.
    CHECK(ElapsedMs(start) < 1000);
    CHECK(player.teardowns() == 0);
    CHECK(player.create_attempts() == 1);
}

TEST_CASE("worker shape: shutdown during a stuck tone still returns") {
    // The #34 hang pin: the device stops pulling data mid-tone (nobody
    // drains) and Shutdown() must still join the worker promptly - the old
    // unbounded wait parked the worker and blocked the join forever.
    FakePlayerWorker player(/*create_succeeds=*/true);
    player.Play(ToneGenerator::StartTone());
    // Gate on the first tone sitting in the dead device's buffer.
    REQUIRE(WaitFor([&player] { return player.tones_enqueued() == 1; }, 2s));

    // The second tone's wait now parks on an undrained buffer.
    player.Play(ToneGenerator::ErrorTone());
    std::this_thread::sleep_for(50ms);

    const auto start = steady_clock::now();
    player.Shutdown();
    CHECK(ElapsedMs(start) < 1000);
    // The stuck tone is dropped rather than played out.
    CHECK(player.tones_enqueued() == 1);
}

TEST_CASE("worker shape: lost device re-creates once per tone, no tight loop") {
    // The device "exists" but never pulls data: after each loss the next
    // tone tears the device down once and gets exactly one re-create
    // attempt; the tone after a (re)creation enqueues into the fresh
    // buffer, the following one stalls on it. Over four tones: two
    // enqueued, two stalled out at their budget - never a spin.
    FakePlayerWorker player(/*create_succeeds=*/true);
    player.Play(ToneGenerator::StartTone());
    player.Play(ToneGenerator::StopTone());
    player.Play(ToneGenerator::StartTone());
    player.Play(ToneGenerator::StopTone());

    REQUIRE(WaitFor([&player] { return player.tones_enqueued() == 2 && player.tones_dropped() == 2; },
                    10s));
    // One teardown of the lost device, one create attempt per tone that
    // needed one (initial + one re-create after the first loss).
    CHECK(player.teardowns() == 1);
    CHECK(player.create_attempts() == 2);

    player.Shutdown();
    CHECK(player.create_attempts() == 2);
}

TEST_CASE("worker shape: absent device drops tones without spinning") {
    // No output device at all: creation fails, every tone is dropped with
    // one bounded attempt each, and the worker parks between tones.
    FakePlayerWorker player(/*create_succeeds=*/false);
    player.Play(ToneGenerator::StartTone());
    player.Play(ToneGenerator::StopTone());

    REQUIRE(WaitFor([&player] { return player.tones_dropped() == 2; }, 5s));
    CHECK(player.tones_enqueued() == 0);
    CHECK(player.teardowns() == 0);
    CHECK(player.create_attempts() == 2);

    player.Shutdown();
}

TEST_CASE("worker shape: recovery after the device returns") {
    // The device is lost mid-run (stop notification); the next tone is
    // dropped and the device torn down, and the tone after that plays on
    // the re-created device (device_ready_ resets after a loss - the
    // second half of issue #34).
    FakePlayerWorker player(/*create_succeeds=*/true);
    player.Play(ToneGenerator::StartTone());
    REQUIRE(WaitFor([&player] { return player.tones_enqueued() == 1; }, 2s));

    // The output device disappears (nobody drains it): the stop
    // notification arrives while the buffer holds the first tone.
    player.NotifyDeviceLost();
    player.Play(ToneGenerator::ErrorTone());

    // A drain thread stands in for the revived device pulling data.
    std::atomic<bool> draining{true};
    std::thread drain([&player, &draining] {
        while (draining.load()) {
            player.DrainOnce();
            std::this_thread::sleep_for(5ms);
        }
    });
    player.Play(ToneGenerator::StopTone());

    REQUIRE(WaitFor([&player] { return player.tones_enqueued() == 2; }, 5s));
    draining = false;
    drain.join();

    // First tone played, second dropped on the dead device, third played
    // on the re-created one; exactly one teardown, two creations.
    CHECK(player.tones_dropped() == 1);
    CHECK(player.teardowns() == 1);
    CHECK(player.create_attempts() == 2);

    player.Shutdown();
}
