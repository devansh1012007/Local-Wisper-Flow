#include "audio/MicPreview.h"

#include "core/Log.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

MicPreview::MicPreview(std::unique_ptr<IAudioCapture> capture, const std::string& device_name)
    : capture_(std::move(capture)), device_name_(device_name) {}

MicPreview::~MicPreview() {
    // A destructor must not throw, but the capture's Stop can fail on its own
    // device; the failure is logged and dropped - the capture's own
    // destructor still releases the device. The flag flips first so the
    // teardown never retries a failing stop.
    if (running_) {
        running_ = false;
        try {
            capture_->Stop();
        } catch (const std::exception& e) {
            lwf::Log::Warning(std::string("mic preview stop failed during teardown: ") +
                              e.what());
        }
    }
}

void MicPreview::Start() {
    if (running_) {
        return;
    }
    capture_->Start();
    running_ = true;
}

void MicPreview::Stop() {
    if (!running_) {
        return;
    }
    running_ = false;
    capture_->Stop();
}

float MicPreview::Level() const {
    if (!running_) {
        return 0.0f;
    }
    // Belt-and-braces: std::clamp passes a NaN through (its comparisons are
    // all false), so a non-finite capture level reads as a silent meter.
    const float level = capture_->AudioLevel();
    if (!std::isfinite(level)) {
        return 0.0f;
    }
    return std::clamp(level, 0.0f, 1.0f);
}

bool MicPreview::Running() const {
    return running_;
}

const std::string& MicPreview::DeviceName() const {
    return device_name_;
}
