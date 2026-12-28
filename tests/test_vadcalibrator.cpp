#include "Fakes.h"
#include "test_env.h"

#include "audio/VadCalibrator.h"
#include "core/IClock.h"
#include "core/VadCalibration.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <vector>

// Issue #49: pins for the two-segment capture harness (src/audio/
// VadCalibrator.cpp). FakeAudioCapture + FakeClock drive everything: the
// `wait` closure advances the fake clock and pushes scripted samples the way
// a real device callback would, so the phase budgets, the segment contents,
// the start/stop bookkeeping and the bounded-wait guarantee are all pinned
// without a microphone.

namespace {

using lwf_test::FakeAudioCapture;
using lwf_test::FakeClock;
using Phase = vadcal::VadCalibrator::PhaseEvent::Phase;

constexpr std::size_t kSliceSamples = 800;  // 50 ms at the fake's 16 kHz

// The calibrator owns (and so destroys) its capture, so the teardown pin
// observes destruction through a sink that outlives the destroyed capture
// (same pattern as the MicPreview tests).
class StopCountingCapture final : public FakeAudioCapture {
public:
    explicit StopCountingCapture(std::atomic<int>& sink) : sink_(&sink) {}

    void Stop() override {
        FakeAudioCapture::Stop();
        sink_->fetch_add(1, std::memory_order_relaxed);
    }

private:
    std::atomic<int>* sink_;
};

}  // namespace

TEST_CASE("harness: collects the silence and speech segments end to end") {
    auto fake = std::make_unique<FakeAudioCapture>();
    FakeAudioCapture& capture = *fake;
    FakeClock clock;
    vadcal::VadCalibrator calibrator(std::move(fake));

    Phase current = Phase::Silence;
    std::vector<Phase> phases;
    const vadcal::VadCalibrator::WaitFn wait = [&](std::chrono::milliseconds slice) {
        clock.Advance(slice.count());
        // The scripted device delivers room tone during the silence phase
        // and normal speech during the speech phase.
        const float amplitude = current == Phase::Silence ? 0.001f : 0.08f;
        capture.Append(std::vector<float>(kSliceSamples, amplitude));
    };
    const vadcal::VadCalibrator::ProgressFn progress =
        [&current, &phases](const vadcal::VadCalibrator::PhaseEvent& event) {
            current = event.phase;
            phases.push_back(event.phase);
        };

    const vadcal::VadCalibrator::Options options;  // 3 s + 4 s in 50 ms slices
    const vadcal::VadCalibrator::Recording recording =
        calibrator.Collect(clock, options, wait, progress);

    CHECK(recording.completed);
    // Two phases => one Start/Stop pair each (the fake's Start clears the
    // buffer, so each phase returns exactly its own segment).
    CHECK(capture.start_count.load() == 2);
    CHECK(capture.stop_count.load() == 2);
    CHECK_FALSE(capture.capturing.load());

    // 3 s and 4 s at 16 kHz in 50 ms slices: 60 and 80 waits exactly.
    CHECK(recording.silence_pcm.size() == 60 * kSliceSamples);
    CHECK(recording.speech_pcm.size() == 80 * kSliceSamples);
    CHECK(recording.silence.samples == 60 * kSliceSamples);
    CHECK(recording.silence.peak == doctest::Approx(0.001));
    CHECK(recording.silence.rms == doctest::Approx(0.001));
    CHECK(recording.speech.peak == doctest::Approx(0.08));
    CHECK(recording.speech.rms == doctest::Approx(0.08));

    // The prompt sequence a UI would show, in order.
    REQUIRE(phases.size() == 3);
    CHECK(phases[0] == Phase::Silence);
    CHECK(phases[1] == Phase::Speech);
    CHECK(phases[2] == Phase::Done);

    // The collected stats feed the pure core and produce a suggestion.
    const vadcal::Suggestion suggestion =
        vadcal::Calibrate(recording.silence, recording.speech);
    CHECK(suggestion.verdict == vadcal::Verdict::Ok);
}

TEST_CASE("harness: custom phase budgets drive exactly their slice count") {
    auto fake = std::make_unique<FakeAudioCapture>();
    FakeAudioCapture& capture = *fake;
    FakeClock clock;
    vadcal::VadCalibrator calibrator(std::move(fake));

    vadcal::VadCalibrator::Options options;
    options.silence_ms = std::chrono::milliseconds(1000);
    options.speech_ms = std::chrono::milliseconds(500);
    options.slice_ms = std::chrono::milliseconds(25);

    const vadcal::VadCalibrator::WaitFn wait = [&](std::chrono::milliseconds slice) {
        clock.Advance(slice.count());
        capture.Append(std::vector<float>(400, 0.02f));  // 25 ms at 16 kHz
    };
    const vadcal::VadCalibrator::Recording recording =
        calibrator.Collect(clock, options, wait);

    CHECK(recording.completed);
    CHECK(recording.silence_pcm.size() == 40 * 400);  // 1 s
    CHECK(recording.speech_pcm.size() == 20 * 400);  // 0.5 s
}

TEST_CASE("harness: a wait that never advances the clock stays bounded") {
    auto fake = std::make_unique<FakeAudioCapture>();
    FakeAudioCapture& capture = *fake;
    FakeClock clock;
    vadcal::VadCalibrator calibrator(std::move(fake));

    int calls = 0;
    const vadcal::VadCalibrator::WaitFn stalled = [&](std::chrono::milliseconds) { ++calls; };
    const vadcal::VadCalibrator::Options options;  // defaults: 3 s / 50 ms

    const vadcal::VadCalibrator::Recording recording =
        calibrator.Collect(clock, options, stalled);

    // The silence phase tops out at its slice cap (60 expected * 4 + 64 =
    // 304 waits), collects nothing and the harness refuses instead of
    // looping forever; the speech phase is skipped entirely.
    CHECK_FALSE(recording.completed);
    CHECK(recording.silence_pcm.empty());
    CHECK(calls == 304);
    CHECK(capture.start_count.load() == 1);
    CHECK(capture.stop_count.load() == 1);
}

TEST_CASE("harness: an empty speech segment refuses, silence still measured") {
    auto fake = std::make_unique<FakeAudioCapture>();
    FakeAudioCapture& capture = *fake;
    FakeClock clock;
    vadcal::VadCalibrator calibrator(std::move(fake));

    Phase current = Phase::Silence;
    const vadcal::VadCalibrator::WaitFn wait = [&](std::chrono::milliseconds slice) {
        clock.Advance(slice.count());
        // The device delivers the silence phase, then goes dead for speech.
        if (current == Phase::Silence) {
            capture.Append(std::vector<float>(kSliceSamples, 0.001f));
        }
    };
    const vadcal::VadCalibrator::ProgressFn progress =
        [&current](const vadcal::VadCalibrator::PhaseEvent& event) { current = event.phase; };

    const vadcal::VadCalibrator::Recording recording =
        calibrator.Collect(clock, vadcal::VadCalibrator::Options{}, wait, progress);

    CHECK_FALSE(recording.completed);
    CHECK(recording.silence_pcm.size() == 60 * kSliceSamples);
    CHECK(recording.silence.rms == doctest::Approx(0.001));
    CHECK(recording.speech_pcm.empty());
    CHECK(recording.speech.samples == 0);
    CHECK(capture.start_count.load() == 2);
}

TEST_CASE("harness: a failing capture Start propagates to the caller") {
    auto fake = std::make_unique<FakeAudioCapture>();
    FakeAudioCapture& capture = *fake;
    capture.fail_start.store(true);
    FakeClock clock;
    vadcal::VadCalibrator calibrator(std::move(fake));

    const vadcal::VadCalibrator::WaitFn wait = [](std::chrono::milliseconds) {};
    CHECK_THROWS_AS(calibrator.Collect(clock, vadcal::VadCalibrator::Options{}, wait),
                    std::runtime_error);
    CHECK(capture.start_count.load() == 1);
    CHECK(capture.stop_count.load() == 0);
}

TEST_CASE("harness: destruction stops a capture left running by a failed collect") {
    std::atomic<int> stops{0};
    FakeClock clock;
    // A wait that blows up mid-phase leaves the capture started; the
    // calibrator's destructor must best-effort-stop it (MicPreview teardown
    // contract) so the device never stays hot.
    {
        auto fake = std::make_unique<StopCountingCapture>(stops);
        FakeAudioCapture& capture = *fake;
        vadcal::VadCalibrator calibrator(std::move(fake));
        const vadcal::VadCalibrator::WaitFn exploding = [](std::chrono::milliseconds) {
            throw std::runtime_error("device vanished mid-wait");
        };
        CHECK_THROWS_AS(calibrator.Collect(clock, vadcal::VadCalibrator::Options{}, exploding),
                        std::runtime_error);
        CHECK(capture.start_count.load() == 1);
        CHECK(stops.load() == 0);
    }
    CHECK(stops.load() == 1);
}
