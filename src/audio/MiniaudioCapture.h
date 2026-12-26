#pragma once

#include "audio/AudioRing.h"
#include "core/IAudioCapture.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "miniaudio.h"

class MiniaudioCapture : public IAudioCapture {
public:
    // W08-1 (post-fix review 2026-12-21): the optional `device_name` selects
    // the capture device to open (the `mic_device` setting). Empty (default) =
    // the session default device, the previous behavior - every existing
    // call site is unaffected. A name that matches no capture device falls
    // back to the default device with a logged warning naming what was
    // available, so an explicit setting is never a silent no-op.
    //
    // Issue #31: the real-time transport ring (bounded by the default
    // max_recording window, 30 s) is preallocated here; the engine grows it
    // through ReserveAudioTransportMs() when its max_recording_ms says so.
    explicit MiniaudioCapture(std::uint32_t sample_rate = 16000, std::uint32_t channels = 1,
                              const std::string& device_name = "");
    ~MiniaudioCapture() override;

    MiniaudioCapture(const MiniaudioCapture&) = delete;
    MiniaudioCapture& operator=(const MiniaudioCapture&) = delete;

    void Start() override;
    void Stop() override;
    // Issue #31: the recording contract moved to the consumer. The callback
    // pushes frames into the ring; the engine worker (or the calibrator /
    // setup mic test) drains through DrainAudio() and owns the accumulation -
    // this returns empty, and GetRecordedAudio()-based callers must drain
    // instead.
    std::vector<float> GetRecordedAudio() override { return {}; }

    // Issue #47 (pre-roll): open the device for ROLLING capture - it stays
    // open between dictations and keeps delivering frames into the transport
    // ring (the engine's worker drains them: between sessions they feed its
    // in-memory pre-roll ring), while NOTHING accumulates on the capture
    // side. Calling it on an already-running device keeps it running.
    // Returns true always - this capture has a rolling path. Fails like
    // Start() when the device cannot run.
    bool BeginRolling() override;

    // Issue #31: worker-side drain of the transport ring. Single consumer:
    // the caller must serialize its drains (the engine wraps every call in
    // drain_mutex_).
    std::size_t DrainAudio(float* dst, std::size_t max_samples) override;
    // Issue #31: grow the transport ring for up to `capacity_ms` of audio
    // (only upwards - a smaller request keeps the current, larger bound).
    // Contract: only call while the device is NOT running; the engine does
    // so at construction, before its first Start()/BeginRolling().
    void ReserveAudioTransportMs(int capacity_ms) override;
    // Issue #31: frames the real-time callback dropped (ring full).
    std::uint64_t DroppedAudioFrames() const override;

    float AudioLevel() const noexcept override;
    int SampleRate() const override { return static_cast<int>(sample_rate_); }
    bool DeviceLost() const override { return device_lost_.load(std::memory_order_relaxed); }

    // #26 (mic recovery): tear the current device down (stop + uninit) and
    // redo the constructor's selection/init - re-enumerate honouring the
    // configured mic_device name (default fallback + the same warning the
    // ctor logs), then re-init. Returns true when the device was
    // re-initialized so the caller may retry Start(); false when it failed
    // (the caller keeps its degraded behavior). The sample rate/channels
    // config and the transport ring survive the reinit, so a successful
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

    // Issue #31: the real-time entry - level bookkeeping (atomic peak with
    // decay) plus a lock-free TryWrite into the preallocated ring, and
    // nothing else. No mutex, no allocation, no sink call, no recording
    // growth: everything the callback used to do runs on the consumer side
    // of the ring (DictationEngine's worker drain).
    void AppendFrames(const float* frames, ma_uint32 frame_count);

    // W08-1/#26: the ctor and Reinitialize() share this - build the capture
    // config, resolve the optional mic_device name, then ma_device_init.
    // Returns false with the failure recorded in init_error_ (the ctor
    // throws on it; Reinitialize() reports and returns false).
    bool OpenDevice();

    // Issue #31: the RT->worker sample transport, preallocated for
    // kDefaultTransportMs of audio (grown by ReserveAudioTransportMs, never
    // resized while the device runs). The callback is the single producer;
    // the drain (engine worker / calibrator thread) is the single consumer.
    std::unique_ptr<AudioRing> ring_;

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
    std::atomic<bool> device_lost_{false};
    std::atomic<float> level_{0.0f};
};
