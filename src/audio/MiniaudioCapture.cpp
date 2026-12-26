#include "audio/MiniaudioCapture.h"

#include "core/Log.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

std::string DescribeResult(ma_result result) {
    const char* description = ma_result_description(result);
    return description != nullptr ? description : "unknown error";
}

constexpr float kLevelDecay = 0.8f;

}

MiniaudioCapture::MiniaudioCapture(std::uint32_t sample_rate, std::uint32_t channels,
                                   const std::string& device_name)
    : sample_rate_(sample_rate), channels_(channels), configured_name_(device_name) {
    if (!OpenDevice()) {
        throw std::runtime_error("MiniaudioCapture: device init failed: " + init_error_);
    }
}

// W08-1/#26: shared by the ctor and Reinitialize(). Mirrors the original
// ctor flow verbatim: build the capture config, resolve the optional
// mic_device name (empty = session default, the previous behavior), then
// ma_device_init. Every miss path falls back to the default device WITH a
// logged warning - an explicit setting must never be a silent no-op.
bool MiniaudioCapture::OpenDevice() {
    ma_device_config config = ma_device_config_init(ma_device_type_capture);
    config.capture.format = ma_format_f32;
    config.capture.channels = channels_;
    config.sampleRate = sample_rate_;
    config.dataCallback = &MiniaudioCapture::DataCallback;
    config.stopCallback = &MiniaudioCapture::StopCallback;
    config.pUserData = this;

    // W08-1: resolve the preferred capture device by name (the
    // `mic_device` setting). The enumerated device ids are owned by the
    // temporary ma_context, so the match is copied into selected_device_,
    // which outlives ma_device_init below.
    selected_device_.reset();
    if (!configured_name_.empty()) {
        ma_context context;
        if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) {
            lwf::Log::Warning("mic_device '" + configured_name_ + "' could not be resolved "
                             "(audio context init failed); using the session default");
        } else {
            ma_device_info* capture_infos = nullptr;
            ma_uint32 capture_count = 0;
            if (ma_context_get_devices(&context, nullptr, nullptr, &capture_infos,
                                       &capture_count) != MA_SUCCESS) {
                lwf::Log::Warning("mic_device '" + configured_name_ + "' could not be resolved "
                                 "(device enumeration failed); using the session default");
            } else {
                std::string available;
                std::string matched_name;
                for (ma_uint32 i = 0; i < capture_count; ++i) {
                    if (configured_name_ == capture_infos[i].name) {
                        selected_device_ = capture_infos[i].id;
                        matched_name = capture_infos[i].name;
                        break;
                    }
                    if (!available.empty()) {
                        available += ", ";
                    }
                    available += capture_infos[i].name;
                }
                if (selected_device_.has_value()) {
                    // #30: remember the resolved name so DeviceName() can
                    // report the device this object actually opened.
                    device_name_ = matched_name;
                    lwf::Log::Info("capture device: " + device_name_);
                } else {
                    lwf::Log::Warning("mic_device '" + configured_name_ +
                                     "' matched no capture device (" +
                                     std::to_string(capture_count) + " available: " +
                                     (available.empty() ? "none" : available) +
                                     "); using the session default");
                }
            }
            ma_context_uninit(&context);
        }
        if (selected_device_.has_value()) {
            config.capture.pDeviceID = &*selected_device_;
        }
    }

    const ma_result result = ma_device_init(nullptr, &config, &device_);
    if (result != MA_SUCCESS) {
        init_error_ = DescribeResult(result);
        return false;
    }
    device_initialized_ = true;
    // #30: remember the name of the device that actually opened for
    // DeviceName() - the setup mic test reports it instead of assuming the
    // configured mic_device was used. The resolved name from the block above
    // is authoritative; otherwise (mic_device unset, or a name that matched
    // nothing and fell back to the session default) ask the initialized
    // device, "" when even that query fails.
    if (device_name_.empty()) {
        char opened[MA_MAX_DEVICE_NAME_LENGTH + 1] = "";
        if (ma_device_get_name(&device_, ma_device_type_capture, opened, sizeof(opened),
                               nullptr) == MA_SUCCESS) {
            device_name_ = opened;
        }
    }
    init_error_.clear();
    return true;
}

bool MiniaudioCapture::Reinitialize() {
    // #26 (mic recovery): a hot-unplugged device (or one whose backend
    // restarted) ends up stopped and stale. Tear it fully down and redo the
    // ctor's selection/init so the next Start() runs on whatever capture
    // device exists NOW - mic_device honoured again, default fallback and
    // warnings included. Contract: the engine calls Reinitialize() only
    // from the Start() failure path in BeginCapture, and a Start() throw
    // means the device never came up, so the device is never running here
    // and ma_device_uninit below can never race a live audio callback.
    // The chunk sink pointer survives (DataCallback still
    // routes through pUserData = this), and a fresh recording buffer keeps
    // the recovered session starting clean.
    // #30: clear the opened-name first so OpenDevice() re-resolves it for
    // the newly-opened device - DeviceName() must not keep reporting the
    // pre-reinit device after a re-open.
    device_name_.clear();
    capturing_.store(false, std::memory_order_relaxed);
    level_.store(0.0f, std::memory_order_relaxed);
    device_lost_.store(false, std::memory_order_relaxed);
    if (device_initialized_) {
        ma_device_uninit(&device_);
        device_initialized_ = false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        recording_.clear();
    }
    if (!OpenDevice()) {
        lwf::Log::Warning("capture device reinitialization failed: " + init_error_ +
                         " - retrying on the next dictation press");
        return false;
    }
    lwf::Log::Info("capture device reinitialized" +
                   (configured_name_.empty() ? std::string()
                                         : " (mic_device '" + configured_name_ + "')"));
    return true;
}

bool MiniaudioCapture::SetDeviceName(const std::string& device_name) {
    // #48 (mic picker): record the new selection, then re-open through the
    // #26 recovery path - the same enumeration, default fallback and
    // warnings the ctor performed, so the next Start() (a dictation press)
    // runs on the newly-selected device. Reinitialize() clears device_name_
    // so DeviceName() reports the re-opened device, not the pre-switch one.
    configured_name_ = device_name;
    return Reinitialize();
}

MiniaudioCapture::~MiniaudioCapture() {
    if (device_initialized_) {
        ma_device_uninit(&device_);
        device_initialized_ = false;
    }
}

void MiniaudioCapture::Start() {
    if (!device_initialized_) {
        throw std::runtime_error("MiniaudioCapture: device not initialized");
    }
    device_lost_.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        recording_.clear();
    }
    capturing_.store(true);
    level_.store(0.0f, std::memory_order_relaxed);
    const ma_result result = ma_device_start(&device_);
    if (result != MA_SUCCESS) {
        capturing_.store(false);
        throw std::runtime_error("MiniaudioCapture: device start failed: " + DescribeResult(result));
    }
}

void MiniaudioCapture::Stop() {
    if (!device_initialized_) {
        throw std::runtime_error("MiniaudioCapture: device not initialized");
    }
    // Issue #25: stop the device BEFORE clearing capturing_. ma_device_stop
    // drains the stop: frames the backend delivers while the call is in
    // progress still reach AppendFrames with capturing_ == true and are
    // appended to the recording (and scored through the chunk sink), so the
    // utterance's in-flight tail is kept; once the call returns no further
    // Data callback can run, so flipping the flag afterwards discards
    // nothing. The old order (flag first) threw those frames away.
    //
    // StopCallback may transiently observe capturing_ == true while the stop
    // drains and mark device_lost_; the reset below (ordered after the
    // barrier) clears it before Stop() returns. DeviceLost() is only read
    // from the engine thread, which is blocked inside this call until then,
    // so no reader can observe the transient flag.
    const ma_result result = ma_device_stop(&device_);
    capturing_.store(false);
    if (result != MA_SUCCESS) {
        throw std::runtime_error("MiniaudioCapture: device stop failed: " + DescribeResult(result));
    }
    level_.store(0.0f, std::memory_order_relaxed);
    device_lost_.store(false, std::memory_order_relaxed);
}

float MiniaudioCapture::AudioLevel() const noexcept {
    return level_.load(std::memory_order_relaxed);
}

void MiniaudioCapture::SetChunkSink(IAudioChunkSink* sink) {
    chunk_sink_ = sink;
}

std::vector<float> MiniaudioCapture::GetRecordedAudio() {
    std::lock_guard<std::mutex> lock(mutex_);
    return recording_;
}

void MiniaudioCapture::AppendFrames(const float* frames, ma_uint32 frame_count) {
    const std::size_t sample_count = static_cast<std::size_t>(frame_count) * channels_;
    if (sample_count == 0) {
        return;
    }

    float peak = 0.0f;
    for (std::size_t i = 0; i < sample_count; ++i) {
        peak = std::max(peak, std::fabs(frames[i]));
    }
    const float previous = level_.load(std::memory_order_relaxed);
    level_.store(std::max(peak, previous * kLevelDecay), std::memory_order_relaxed);

    if (!capturing_.load(std::memory_order_relaxed)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        recording_.insert(recording_.end(), frames, frames + sample_count);
    }
    if (chunk_sink_ != nullptr) {
        chunk_sink_->OnAudioChunk(frames, frame_count);
    }
}

void MiniaudioCapture::DataCallback(ma_device* device, void*, const void* input,
                                    ma_uint32 frame_count) {
    auto* self = static_cast<MiniaudioCapture*>(device->pUserData);
    if (self == nullptr || input == nullptr || frame_count == 0) {
        return;
    }
    self->AppendFrames(static_cast<const float*>(input), frame_count);
}

void MiniaudioCapture::StopCallback(ma_device* device) {
    auto* self = static_cast<MiniaudioCapture*>(device->pUserData);
    if (self == nullptr) {
        return;
    }
    if (self->capturing_.load(std::memory_order_relaxed)) {
        self->device_lost_.store(true, std::memory_order_relaxed);
    }
}
