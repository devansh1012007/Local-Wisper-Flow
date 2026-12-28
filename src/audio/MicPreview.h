#pragma once

#include "core/IAudioCapture.h"

#include <memory>
#include <string>

// Onboarding mic-test preview (issue #29): the welcome wizard's level bar
// used to read the engine capture's AudioLevel(), which is non-zero only
// while the engine is recording - during the wizard no engine capture is
// running, so the bar was dead and the step could never pass. MicPreview
// owns its own injected capture, starts it in preview mode while the step
// is visible and exposes a normalized (0..1) level derived from the
// capture's AudioLevel(); Stop() (or destruction) stops it cleanly.
//
// Depends only on the IAudioCapture interface, so it builds in the light
// build (MiniaudioCapture itself is FULL-build only). Pure in-memory: no
// file or network APIs (src/audio hygiene).
//
// Threading: not thread-safe - Start(), Stop(), Level() and destruction are
// all invoked from a single thread, the UI render thread.
class MicPreview {
public:
    // `device_name` is the mic_device setting the caller resolved the capture
    // with; kept for wiring/inspection (inert with the test fakes - the fake
    // capture ignores it).
    explicit MicPreview(std::unique_ptr<IAudioCapture> capture,
                         const std::string& device_name = std::string());
    ~MicPreview();

    MicPreview(const MicPreview&) = delete;
    MicPreview& operator=(const MicPreview&) = delete;

    // Starts the capture in preview mode. Idempotent: starting an already
    // running preview is a no-op. Propagates a failing capture Start().
    void Start();

    // Stops the capture and returns the meter to zero. Idempotent: stopping
    // a stopped preview is a no-op.
    void Stop();

    // Normalized 0..1 meter level derived from the capture's AudioLevel()
    // (clamped into range); exactly zero while the preview is not running.
    float Level() const;

    bool Running() const;

    // The device name the caller resolved the capture with.
    const std::string& DeviceName() const;

private:
    std::unique_ptr<IAudioCapture> capture_;
    std::string device_name_;
    bool running_ = false;
};
