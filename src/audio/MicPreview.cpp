#include "audio/MicPreview.h"

#include <algorithm>
#include <utility>

MicPreview::MicPreview(std::unique_ptr<IAudioCapture> capture, const std::string& device_name)
    : capture_(std::move(capture)), device_name_(device_name) {}

MicPreview::~MicPreview() {
    // A destructor must not throw, and the capture's Stop can fail on its
    // own device; the flag flips first so the dtor never retries a failing
    // stop (the capture's own destructor still releases the device).
    if (running_) {
        running_ = false;
        try {
            capture_->Stop();
        } catch (...) {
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
    return std::clamp(capture_->AudioLevel(), 0.0f, 1.0f);
}

bool MicPreview::Running() const {
    return running_;
}

const std::string& MicPreview::DeviceName() const {
    return device_name_;
}
