#include "audio/VadCalibrator.h"

#include "core/Log.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace vadcal {
namespace {

// Bounded wait budget per phase: the expected slice count (budget / slice)
// times slack, plus a fixed allowance so a zero-length slice cannot zero the
// cap. A wait() that never advances the clock tops out here instead of
// hanging the calibration.
int SliceCap(std::chrono::milliseconds budget, std::chrono::milliseconds slice) {
    const std::int64_t step = std::max<std::int64_t>(slice.count(), 1);
    const std::int64_t expected = budget.count() / step;
    return static_cast<int>(expected * 4 + 64);
}

}  // namespace

VadCalibrator::VadCalibrator(std::unique_ptr<IAudioCapture> capture)
    : capture_(std::move(capture)) {}

VadCalibrator::~VadCalibrator() {
    // Same contract as MicPreview (issue #29): a destructor must not throw,
    // but a failed Collect() may leave a started capture behind - stop it
    // best-effort and log; the capture's own destructor releases the device
    // either way.
    if (running_) {
        running_ = false;
        try {
            capture_->Stop();
        } catch (const std::exception& e) {
            lwf::Log::Warning(std::string("vad calibrator stop failed during teardown: ") +
                              e.what());
        }
    }
}

std::vector<float> VadCalibrator::CollectPhase(const IClock& clock,
                                               std::chrono::milliseconds budget,
                                               std::chrono::milliseconds slice,
                                               const WaitFn& wait) {
    capture_->Start();
    running_ = true;
    const std::int64_t started = clock.NowMs();
    const int cap = SliceCap(budget, slice);
    for (int i = 0; i < cap; ++i) {
        if (clock.NowMs() - started >= budget.count()) {
            break;
        }
        wait(slice);
    }
    capture_->Stop();
    running_ = false;
    return capture_->GetRecordedAudio();
}

VadCalibrator::Recording VadCalibrator::Collect(const IClock& clock, const Options& options,
                                                 const WaitFn& wait,
                                                 const ProgressFn& progress) {
    Recording recording;
    if (progress != nullptr) {
        progress(PhaseEvent{PhaseEvent::Phase::Silence, options.silence_ms});
    }
    recording.silence_pcm =
        CollectPhase(clock, options.silence_ms, options.slice_ms, wait);
    recording.silence = ComputeSegmentStats(recording.silence_pcm);

    if (recording.silence_pcm.empty()) {
        // No noise-floor measurement at all: there is nothing the speech
        // segment could calibrate against - stop here (completed stays false)
        // instead of recording a second pointless segment.
        if (progress != nullptr) {
            progress(PhaseEvent{PhaseEvent::Phase::Done, std::chrono::milliseconds(0)});
        }
        return recording;
    }

    if (progress != nullptr) {
        progress(PhaseEvent{PhaseEvent::Phase::Speech, options.speech_ms});
    }
    recording.speech_pcm = CollectPhase(clock, options.speech_ms, options.slice_ms, wait);
    recording.speech = ComputeSegmentStats(recording.speech_pcm);
    recording.completed = !recording.speech_pcm.empty();

    if (progress != nullptr) {
        progress(PhaseEvent{PhaseEvent::Phase::Done, std::chrono::milliseconds(0)});
    }
    return recording;
}

}  // namespace vadcal
