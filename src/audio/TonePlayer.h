#pragma once

#include "core/IToneFeedback.h"
#include "core/ToneGenerator.h"
#include "audio/TonePlayerPolicy.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace ToneGenerator {

struct DeviceState;

class TonePlayer final : public IToneFeedback {
public:
    // W08-1 (post-fix review 2026-12-21): out-of-line. The defaulted ctor
    // here forced the implicit member destruction of the pimpl (incomplete
    // DeviceState) into every constructing TU - the header alone could not
    // compile a user (the class was dead source at HEAD, so nothing caught
    // it; the daemon wiring is its first consumer since).
    TonePlayer();
    ~TonePlayer();

    TonePlayer(const TonePlayer&) = delete;
    TonePlayer& operator=(const TonePlayer&) = delete;

    void Play(const ToneSpec& spec, double volume) override;
    void Shutdown();

private:
    void WorkerLoop();
    void EnsureDeviceLocked();
    // Issue #34: the dead-device teardown extracted so Shutdown and the
    // worker's re-create path both uninit the device exactly once.
    void DestroyDeviceLocked();

    std::thread worker_;
    std::deque<ToneSpec> queue_;
    std::condition_variable condition_;
    mutable std::mutex mutex_;
    bool running_ = false;
    bool device_ready_ = false;
    void* device_ = nullptr;
    std::unique_ptr<DeviceState> state_;
    // Issue #34: bounded re-create accounting after a device loss (the
    // policy half lives in audio/TonePlayerPolicy.h).
    ToneDeviceRecovery recovery_;
    double volume_ = 0.3;
};

}
