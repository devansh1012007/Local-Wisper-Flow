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

    void SetChunkSink(IAudioChunkSink* sink) override;
    float AudioLevel() const noexcept override;
    int SampleRate() const override { return static_cast<int>(sample_rate_); }
    bool DeviceLost() const override { return device_lost_.load(std::memory_order_relaxed); }

    // #30 (setup mic test): the name of the capture device this object
    // opened - the configured mic_device when it resolved, otherwise the
    // name of the session-default/fallback device that actually opened
    // ("" when the query fails). Lets the setup mic test report the device
    // it really tested: when a non-empty mic_device was requested and this
    // returns a different name, the requested device did not open and the
    // test fails instead of passing on another device.
    std::string DeviceName() const { return device_name_; }

private:
    static void DataCallback(ma_device* device, void* output, const void* input,
                             ma_uint32 frame_count);
    static void StopCallback(ma_device* device);

    void AppendFrames(const float* frames, ma_uint32 frame_count);

    std::uint32_t sample_rate_;
    std::uint32_t channels_;
    ma_device device_{};
    // W08-1: the resolved device id (by value - the enumerated ids are owned
    // by the enumeration context) so it outlives ma_device_init.
    std::optional<ma_device_id> selected_device_;
    // #30: the resolved device name behind DeviceName(); "" when the opened
    // device's name was not resolved (the session default path).
    std::string device_name_;
    bool device_initialized_ = false;
    std::atomic<bool> capturing_{false};
    std::atomic<bool> device_lost_{false};
    std::atomic<float> level_{0.0f};
    IAudioChunkSink* chunk_sink_ = nullptr;
    std::mutex mutex_;
    std::vector<float> recording_;
};
