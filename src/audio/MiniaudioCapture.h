#pragma once

#include "core/IAudioCapture.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "miniaudio.h"

class MiniaudioCapture : public IAudioCapture {
public:
    // W08-1 (post-fix review 2026-12-21): the optional `device_name` selects
    // the capture device to open (the `mic_device` setting). Empty (default) =
    // the session default device, the previous behavior - every existing
    // call site is unaffected. A name that matches no capture device falls
    // back to the default device with a logged warning naming what was
    // available, so an explicit setting is never a silent no-op.
    explicit MiniaudioCapture(std::uint32_t sample_rate = 16000, std::uint32_t channels = 1,
                              const std::string& device_name = "");
    ~MiniaudioCapture() override;

    MiniaudioCapture(const MiniaudioCapture&) = delete;
    MiniaudioCapture& operator=(const MiniaudioCapture&) = delete;

    void Start() override;
    void Stop() override;
    std::vector<float> GetRecordedAudio() override;

    // Issue #47 (pre-roll): open the device for ROLLING capture - it stays
    // open between dictations and keeps delivering chunks to the chunk sink
    // (the engine feeds its in-memory pre-roll ring from between-session
    // audio), while NOTHING accumulates in the session recording: the
    // engine owns the session audio while rolling, and the recording is
    // never written to disk. Calling it on an already-running device keeps
    // it running and only closes the recording side (the ended session's
    // audio stays readable for the caller's GetRecordedAudio() read that
    // follows; the next Start() resets the recording head). Returns true
    // always - this capture has a rolling path. Fails like Start() when the
    // device cannot run.
    bool BeginRolling() override;

    void SetChunkSink(IAudioChunkSink* sink) override;
    float AudioLevel() const noexcept override;
    int SampleRate() const override { return static_cast<int>(sample_rate_); }
    bool DeviceLost() const override { return device_lost_.load(std::memory_order_relaxed); }

    // #26 (mic recovery): tear the current device down (stop + uninit) and
    // redo the constructor's selection/init - re-enumerate honouring the
    // configured mic_device name (default fallback + the same warning the
    // ctor logs), then re-init. Returns true when the device was
    // re-initialized so the caller may retry Start(); false when it failed
    // (the caller keeps its degraded behavior). The chunk sink pointer and
    // the sample rate/channels config survive the reinit, so a successful
    // Start() afterwards delivers audio exactly as before the loss.
    // Engine contract: called only after a Start() failure, i.e. while the
    // device is not running.
    bool Reinitialize() override;

    // #30 (setup mic test): the name of the capture device this object
    // opened - the configured mic_device when it resolved, otherwise the
    // name of the session-default/fallback device that actually opened
    // ("" when the query fails). Lets the setup mic test report the device
    // it really tested: when a non-empty mic_device was requested and this
    // returns a different name, the requested device did not open and the
    // test fails instead of passing on another device.
    std::string DeviceName() const { return device_name_; }

    // #48 (mic picker): re-target the configured mic_device selection onto
    // `device_name` and re-open the capture on it - the live-switch seam the
    // engine drives (SetMicDevice) when the daemon's SIGHUP reload sees a
    // changed mic_device, so a user can switch mics without editing the
    // config by hand or restarting. Updates configured_name_ (the same
    // selection the ctor resolved), then runs the exact Reinitialize()
    // flow: default fallback with the same warnings the ctor logs, and
    // Reinitialize()'s verdict. Contract inherited from Reinitialize():
    // never call while the device is running (the engine only applies a
    // pending switch between sessions).
    bool SetDeviceName(const std::string& device_name) override;

private:
    static void DataCallback(ma_device* device, void* output, const void* input,
                             ma_uint32 frame_count);
    static void StopCallback(ma_device* device);

    void AppendFrames(const float* frames, ma_uint32 frame_count);

    // W08-1/#26: the ctor and Reinitialize() share this - build the capture
    // config, resolve the optional mic_device name, then ma_device_init.
    // Returns false with the failure recorded in init_error_ (the ctor
    // throws on it; Reinitialize() reports and returns false).
    bool OpenDevice();

    std::uint32_t sample_rate_;
    std::uint32_t channels_;
    // W08-1/#26: the configured mic_device selection, remembered so
    // Reinitialize() re-enumerates the same way the ctor did.
    std::string configured_name_;
    ma_device device_{};
    // W08-1: the resolved device id (by value - the enumerated ids are owned
    // by the enumeration context) so it outlives ma_device_init.
    std::optional<ma_device_id> selected_device_;
    // #30: the name of the capture device this object actually opened -
    // set by OpenDevice() (resolved or queried) and cleared by
    // Reinitialize() so a re-open re-resolves it.
    std::string device_name_;
    bool device_initialized_ = false;
    std::string init_error_;  // last OpenDevice() failure description
    std::atomic<bool> capturing_{false};
    // Issue #47: the session-recording side of the device. capturing_ is
    // "the device runs and delivers chunks"; session_recording_ is "frames
    // append to the recording". Start() arms both; Stop() closes both
    // (after the drain, preserving #25's in-flight tail); BeginRolling()
    // opens or keeps the device with the recording side closed so rolling
    // keeps bounded memory while the chunk sink keeps receiving.
    std::atomic<bool> session_recording_{false};
    std::atomic<bool> device_lost_{false};
    std::atomic<float> level_{0.0f};
    IAudioChunkSink* chunk_sink_ = nullptr;
    std::mutex mutex_;
    std::vector<float> recording_;
};
