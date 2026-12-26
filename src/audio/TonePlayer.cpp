#include "audio/TonePlayer.h"

#include <miniaudio.h>

#include <algorithm>

namespace ToneGenerator {

namespace {

constexpr int kToneSampleRate = 16000;

}

// Issue #34: the playback-side pimpl now derives from the portable policy
// state (audio/TonePlayerPolicy.h) so the worker's device wait runs the
// exact AwaitDeviceReady() the light build pins in lwf_tests.
struct DeviceState : ToneDeviceSharedState {
};

static void ToneDataCallback(ma_device* device, void* output, const void*, std::uint32_t frames) {
    auto* state = static_cast<DeviceState*>(device->pUserData);
    if (state == nullptr) {
        return;
    }
    auto* out = static_cast<float*>(output);
    std::lock_guard<std::mutex> lock(state->mutex);
    for (std::uint32_t i = 0; i < frames; ++i) {
        if (state->position < state->active.size()) {
            out[i] = state->active[state->position++];
        } else {
            out[i] = 0.0f;
        }
    }
    if (state->position >= state->active.size() && !state->active.empty()) {
        state->active.clear();
        state->position = 0;
        state->done_cv.notify_all();
    }
}

// Issue #34: miniaudio posts a stopped notification when the playback
// device is invalidated or its backend dies (device unplugged, PulseAudio
// suspend, CoreAudio device switch, ...). This runs on the device's own
// thread, so it only flags the loss and wakes the worker - the teardown and
// the bounded re-create happen on the worker thread, never here (the
// miniaudio contract forbids restart/uninit from the callback).
static void ToneStopCallback(const ma_device_notification* notification) {
    if (notification == nullptr || notification->type != ma_device_notification_type_stopped) {
        return;
    }
    if (notification->pDevice == nullptr) {
        return;
    }
    auto* state = static_cast<DeviceState*>(notification->pDevice->pUserData);
    if (state == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    state->device_lost = true;
    state->done_cv.notify_all();
}

TonePlayer::TonePlayer() = default;

TonePlayer::~TonePlayer() {
    Shutdown();
}

void TonePlayer::Play(const ToneSpec& spec, double volume) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            running_ = true;
            worker_ = std::thread([this] { WorkerLoop(); });
        }
        volume_ = volume;
        queue_.push_back(spec);
    }
    condition_.notify_one();
}

void TonePlayer::Shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            return;
        }
        running_ = false;
    }
    condition_.notify_all();
    // Issue #34: the worker may be parked on the device wait (a long or
    // stalled tone), not on condition_ - wake that wait as well, or the
    // join below blocks forever on a device that stopped pulling data.
    // state_ is stable from here on: the worker only re-creates or tears it
    // down while running_ (which just flipped), and the only other reset is
    // the DestroyDeviceLocked below, after the join.
    ToneDeviceSharedState* state = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state = state_.get();
    }
    if (state != nullptr) {
        std::lock_guard<std::mutex> dlock(state->mutex);
        state->stop_requested = true;
        state->done_cv.notify_all();
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    DestroyDeviceLocked();
    recovery_ = ToneDeviceRecovery{};
}

void TonePlayer::EnsureDeviceLocked() {
    if (device_ready_ || !running_) {
        return;
    }
    state_ = std::make_unique<DeviceState>();
    auto* device = new ma_device();
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 1;
    config.sampleRate = kToneSampleRate;
    config.dataCallback = &ToneDataCallback;
    // Issue #34: the stop notification is what marks the device dead so the
    // worker can re-create it on the next tone (device_ready_ used to stay
    // set forever after a loss).
    config.notificationCallback = &ToneStopCallback;
    config.pUserData = state_.get();
    if (ma_device_init(nullptr, &config, device) != MA_SUCCESS) {
        delete device;
        state_.reset();
        return;
    }
    if (ma_device_start(device) != MA_SUCCESS) {
        ma_device_uninit(device);
        delete device;
        state_.reset();
        return;
    }
    device_ = device;
    device_ready_ = true;
}

void TonePlayer::DestroyDeviceLocked() {
    if (device_ != nullptr) {
        ma_device_uninit(static_cast<ma_device*>(device_));
        delete static_cast<ma_device*>(device_);
        device_ = nullptr;
    }
    state_.reset();
    device_ready_ = false;
}

void TonePlayer::WorkerLoop() {
    for (;;) {
        ToneSpec spec;
        double volume = 0.3;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait(lock, [this] { return !queue_.empty() || !running_; });
            if (!running_ && queue_.empty()) {
                return;
            }
            if (queue_.empty()) {
                continue;
            }
            spec = queue_.front();
            queue_.pop_front();
            // W08-1 note (2026-12-21): volume_ is written by Play() under
            // mutex_; read it here under the same lock instead of racing
            // the unlocked read the reviewer flagged as latent.
            volume = volume_;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_) {
                // Shutdown() is in flight: leave the device alone (it is
                // torn down after the join) and exit promptly instead of
                // playing into a device the teardown below would race.
                return;
            }
            // Issue #34: a device lost since the last tone is torn down
            // once, then re-created with exactly one attempt per tone - a
            // permanently absent output device can never spin this loop.
            recovery_.BeginTone();
            if (recovery_.NeedsTeardown()) {
                DestroyDeviceLocked();
                recovery_.MarkTornDown();
            }
            if (!device_ready_ && recovery_.ShouldAttemptRecreate()) {
                EnsureDeviceLocked();
                if (device_ready_) {
                    recovery_.MarkRecreated();
                }
            }
        }
        if (!device_ready_) {
            // Creation failed this tone: drop it; the next queued tone
            // gets the next single attempt.
            continue;
        }

        const std::vector<float> samples =
            Generate(kToneSampleRate, spec.frequency_hz, spec.duration_ms, 10, volume);
        // Issue #34: the unbounded done_cv.wait() here was the hang - a
        // device that stopped pulling data parked the worker forever and
        // Shutdown() then blocked on the join. The wait is bounded by the
        // tone's own duration plus slack and also wakes on device loss and
        // on shutdown.
        switch (AwaitDeviceReady(*state_, spec.duration_ms)) {
            case ToneWaitOutcome::Shutdown: {
                return;
            }
            case ToneWaitOutcome::DeviceStalled: {
                std::lock_guard<std::mutex> lock(mutex_);
                // The device stopped pulling data (stop notification, or
                // the bounded wait expired with the tone unfinished): reset
                // device_ready_ so the next tone tears the dead device down
                // and re-creates it, and drop this tone - the device never
                // pulled it.
                recovery_.MarkDeviceLost();
                device_ready_ = false;
                continue;
            }
            case ToneWaitOutcome::Ready: {
                break;
            }
        }
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->active = samples;
            state_->position = 0;
        }
    }
}

}
