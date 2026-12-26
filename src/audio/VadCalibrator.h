#pragma once

// Issue #49: the two-segment capture harness around the pure calibration
// core (core/VadCalibration.h). Owns an IAudioCapture the way MicPreview
// does (issue #29 ownership pattern) and records one silence segment (the
// noise floor) followed by one speech segment, then reduces both to
// SegmentStats for the pure Calibrate() decision.
//
// Time is injected: Collect() never sleeps by itself - it measures the
// phase budgets through the IClock and hands the wall-clock waiting to the
// caller's `wait(slice)` callback (the CLI sleeps; tests advance a fake
// clock and push scripted samples). The loop is bounded per phase (expected
// slice count * 4 + slack) so a `wait` that never advances the clock still
// terminates with whatever was recorded.
//
// Depends only on the IAudioCapture + IClock interfaces, so it builds in
// the light build (fakes drive the tests; FULL builds feed it a
// MiniaudioCapture). Pure in-memory: no files, no network (src/audio
// hygiene).
//
// Issue #31: the capture records nothing itself anymore - its real-time
// callback pushes frames into the preallocated transport ring, and THIS
// harness drains them on its own (calling) thread: once after every wait
// slice and once after Stop(), so the phase's audio is owned here exactly
// like the engine worker owns a session's. Single-threaded by design -
// Collect() is called from the CLI/UI thread, and the drain is the ring's
// one consumer.
#include "core/IAudioCapture.h"
#include "core/IClock.h"
#include "core/VadCalibration.h"

#include <chrono>
#include <functional>
#include <memory>
#include <vector>

namespace vadcal {

class VadCalibrator {
public:
    struct Options {
        // Silence (noise-floor) and speech segment budgets, and the slice
        // the `wait` callback is asked to pass per call.
        std::chrono::milliseconds silence_ms{3000};
        std::chrono::milliseconds speech_ms{4000};
        std::chrono::milliseconds slice_ms{50};
    };

    // Emitted once per phase BEFORE the segment recording starts (so the UI
    // can prompt the user), and once after everything completed.
    struct PhaseEvent {
        enum class Phase { Silence, Speech, Done };
        Phase phase = Phase::Silence;
        std::chrono::milliseconds duration_ms{0};  // phase budget; 0 for Done
    };

    struct Recording {
        std::vector<float> silence_pcm;
        std::vector<float> speech_pcm;
        SegmentStats silence;
        SegmentStats speech;
        // True when BOTH segments captured audio (non-zero samples). False
        // means at least one segment is empty (device start failure, no
        // microphone, a stalled clock) and no calibration decision should be
        // made from it.
        bool completed = false;
    };

    using WaitFn = std::function<void(std::chrono::milliseconds)>;
    using ProgressFn = std::function<void(const PhaseEvent&)>;

    explicit VadCalibrator(std::unique_ptr<IAudioCapture> capture);
    ~VadCalibrator();

    VadCalibrator(const VadCalibrator&) = delete;
    VadCalibrator& operator=(const VadCalibrator&) = delete;

    // Runs the two-segment collection and reduces both segments to stats.
    // One-shot: each phase drains the capture's transport into a fresh
    // buffer, so a second Collect on the same calibrator records over the
    // first (callers build one calibrator per calibration run). Propagates
    // capture Start()/Stop() failures to the caller (the CLI reports them
    // like the setup mic test does); the destructor then best-effort-stops
    // a still-running capture.
    Recording Collect(const IClock& clock, const Options& options, const WaitFn& wait,
                      const ProgressFn& progress = nullptr);

private:
    // Records one segment: Start, wait until the budget elapses on `clock`
    // (bounded) while draining the transport ring into the phase buffer,
    // Stop, one final drain, return the accumulated samples.
    std::vector<float> CollectPhase(const IClock& clock, std::chrono::milliseconds budget,
                                     std::chrono::milliseconds slice, const WaitFn& wait);
    // Issue #31: pops everything the real-time side pushed into the capture's
    // transport ring into `pcm` (the calibrator's own accumulation).
    void DrainInto(std::vector<float>& pcm);

    std::unique_ptr<IAudioCapture> capture_;
    bool running_ = false;  // capture running on behalf of this calibrator
};

}  // namespace vadcal
