#include "Fakes.h"

#include "audio/MicPreview.h"
#include "core/IAudioCapture.h"

#include <doctest/doctest.h>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

using lwf_test::FakeAudioCapture;

// Issue #29 regression pins for the onboarding mic meter. FakeAudioCapture
// keeps the Start/Stop bookkeeping and the Append drive hook (issue #31: the
// Append now feeds the transport ring), but its AudioLevel() is the
// IAudioCapture default (always zero) - MicPreview reads AudioLevel(), so
// the level-reporting fake below derives it from the frames pushed through
// its own record (the real capture computes the peak on its real-time
// callback; the fake records what Append saw and reports the peak of it).
class LevelReportingCapture final : public FakeAudioCapture {
public:
    void Append(const std::vector<float>& samples) override {
        pushed_.insert(pushed_.end(), samples.begin(), samples.end());
        FakeAudioCapture::Append(samples);
    }

    float AudioLevel() const override {
        float peak = 0.0f;
        for (const float sample : pushed_) {
            peak = std::max(peak, std::fabs(sample));
        }
        return peak;
    }

private:
    std::vector<float> pushed_;
};

// MicPreview owns (and so destroys) its capture, so destruction-stop is
// observed through a sink that outlives the destroyed capture.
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

// Issue #29 review pin: std::clamp alone would pass a NaN through (its
// comparisons are all false), so a non-finite capture level must be
// sanitized to a silent meter instead of leaking into the bar.
class NanLevelCapture final : public FakeAudioCapture {
public:
    float AudioLevel() const override {
        return std::numeric_limits<float>::quiet_NaN();
    }
};

}  // namespace

TEST_CASE("mic preview: start drives the capture and the level follows frames") {
    auto fake = std::make_unique<LevelReportingCapture>();
    LevelReportingCapture& capture = *fake;
    MicPreview preview(std::move(fake), "Front Mic");

    CHECK_FALSE(preview.Running());
    CHECK(preview.Level() == doctest::Approx(0.0f));

    preview.Start();
    CHECK(preview.Running());
    CHECK(capture.start_count.load() == 1);
    CHECK(capture.capturing.load());

    // No frames yet: the meter stays at zero while the preview runs.
    CHECK(preview.Level() == doctest::Approx(0.0f));

    capture.Append({0.0f, 0.5f, -0.25f});
    CHECK(preview.Level() == doctest::Approx(0.5f));

    // Normalized: an out-of-range capture level clamps into 0..1.
    capture.Append({1.7f});
    CHECK(preview.Level() == doctest::Approx(1.0f));
}

TEST_CASE("mic preview: stop returns the level to zero") {
    auto fake = std::make_unique<LevelReportingCapture>();
    LevelReportingCapture& capture = *fake;
    MicPreview preview(std::move(fake));

    preview.Start();
    capture.Append({0.0f, 0.6f});
    CHECK(preview.Level() == doctest::Approx(0.6f));

    preview.Stop();
    CHECK_FALSE(preview.Running());
    CHECK(capture.stop_count.load() == 1);
    CHECK_FALSE(capture.capturing.load());
    // Zero even though the fake still holds the pushed frames: the meter is
    // gated on the preview's running state, not just the capture's level.
    CHECK(preview.Level() == doctest::Approx(0.0f));
}

TEST_CASE("mic preview: a NaN capture level reads as zero, not NaN") {
    MicPreview preview(std::make_unique<NanLevelCapture>());

    preview.Start();
    CHECK(preview.Running());
    // The isfinite guard pins the pathological input to a silent meter;
    // without it std::clamp would hand the NaN straight to the bar.
    CHECK(preview.Level() == doctest::Approx(0.0f));
}

TEST_CASE("mic preview: the mic device name is carried, inert with fakes") {
    auto fake = std::make_unique<FakeAudioCapture>();
    FakeAudioCapture& capture = *fake;
    MicPreview preview(std::move(fake), "USB Headset");

    CHECK(preview.DeviceName() == "USB Headset");

    // Inert: the name changes nothing about how the capture is driven.
    preview.Start();
    CHECK(capture.start_count.load() == 1);
    preview.Stop();
    CHECK(capture.stop_count.load() == 1);

    MicPreview unnamed(std::make_unique<FakeAudioCapture>());
    CHECK(unnamed.DeviceName().empty());
}

TEST_CASE("mic preview: double start and double stop are idempotent") {
    auto fake = std::make_unique<FakeAudioCapture>();
    FakeAudioCapture& capture = *fake;
    MicPreview preview(std::move(fake));

    // Stop before any start is a no-op.
    preview.Stop();
    CHECK(capture.stop_count.load() == 0);

    preview.Start();
    preview.Start();
    CHECK(capture.start_count.load() == 1);

    preview.Stop();
    preview.Stop();
    CHECK(capture.stop_count.load() == 1);

    // Restart after a stop drives the capture again, once.
    preview.Start();
    preview.Start();
    CHECK(capture.start_count.load() == 2);
}

TEST_CASE("mic preview: destruction stops a running preview") {
    std::atomic<int> stops{0};
    {
        MicPreview preview(std::make_unique<StopCountingCapture>(stops));
        preview.Start();
        CHECK(stops.load() == 0);
    }
    CHECK(stops.load() == 1);

    // Destroying a stopped preview does not stop again.
    std::atomic<int> idle_stops{0};
    {
        MicPreview preview(std::make_unique<StopCountingCapture>(idle_stops));
        preview.Start();
        preview.Stop();
        CHECK(idle_stops.load() == 1);
    }
    CHECK(idle_stops.load() == 1);
}
