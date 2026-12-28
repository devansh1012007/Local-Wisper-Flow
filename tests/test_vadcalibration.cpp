#include "Fakes.h"
#include "EngineHarness.h"
#include "test_env.h"

#include "core/ConfigManager.h"
#include "core/DictationEngine.h"
#include "core/IVadProvider.h"
#include "core/SettingsStore.h"
#include "core/VadCalibration.h"

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

// Issue #49: pins for the portable VAD calibration core (src/core/
// VadCalibration.cpp) plus the "applies live" seams the calibration writes
// through: the settings schema/store round trip and the engine's live
// threshold push (DictationEngine::SetVadThreshold). Pure math first, then
// the wiring - the capture harness has its own file (test_vadcalibrator.cpp).

namespace {

vadcal::SegmentStats Stats(double peak, double rms, std::size_t samples) {
    vadcal::SegmentStats stats;
    stats.peak = peak;
    stats.rms = rms;
    stats.samples = samples;
    return stats;
}

std::vector<float> Filled(std::size_t count, float amplitude) {
    return std::vector<float>(count, amplitude);
}

// A VAD whose window decisions track a live threshold (amplitude peak vs
// the bar) so a test can pin that the engine's SetVadThreshold changes the
// very next window's verdict without any restart.
class ThresholdVad final : public IVadProvider {
public:
    explicit ThresholdVad(float initial) : threshold_(initial) {}

    bool IsSpeech(const std::vector<float>& chunk) override {
        float peak = 0.0f;
        for (const float sample : chunk) {
            peak = std::max(peak, std::fabs(sample));
        }
        return peak > threshold_.load(std::memory_order_relaxed);
    }

    void SetThreshold(float threshold) override {
        threshold_set_count_.fetch_add(1, std::memory_order_relaxed);
        threshold_.store(threshold, std::memory_order_relaxed);
    }

    float threshold() const { return threshold_.load(std::memory_order_relaxed); }
    int threshold_set_count() const { return threshold_set_count_.load(std::memory_order_relaxed); }

private:
    std::atomic<float> threshold_;
    std::atomic<int> threshold_set_count_{0};
};

}  // namespace

TEST_CASE("segment stats: peak, rms and sample count over a known segment") {
    const std::vector<float> pcm{0.0f, 0.5f, -0.25f, 0.25f};
    const vadcal::SegmentStats stats = vadcal::ComputeSegmentStats(pcm);
    CHECK(stats.samples == 4);
    CHECK(stats.peak == doctest::Approx(0.5));
    // rms = sqrt((0 + 0.25 + 0.0625 + 0.0625) / 4)
    CHECK(stats.rms == doctest::Approx(0.30618621784789724));
}

TEST_CASE("segment stats: an empty segment is all zeros") {
    const vadcal::SegmentStats stats = vadcal::ComputeSegmentStats({});
    CHECK(stats.samples == 0);
    CHECK(stats.peak == doctest::Approx(0.0));
    CHECK(stats.rms == doctest::Approx(0.0));
}

TEST_CASE("segment stats: non-finite samples are skipped, not averaged in") {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const std::vector<float> pcm{nan, 0.2f, -0.2f, nan};
    const vadcal::SegmentStats stats = vadcal::ComputeSegmentStats(pcm);
    CHECK(stats.samples == 2);
    CHECK(stats.peak == doctest::Approx(0.2));
    CHECK(stats.rms == doctest::Approx(0.2));
}

TEST_CASE("suggestion clamp: bounded to [0.05, 0.95] and NaN-guarded") {
    CHECK(vadcal::ClampSuggestion(0.5) == doctest::Approx(0.5));
    CHECK(vadcal::ClampSuggestion(0.01) == doctest::Approx(vadcal::kMinSuggestion));
    CHECK(vadcal::ClampSuggestion(0.99) == doctest::Approx(vadcal::kMaxSuggestion));
    CHECK(vadcal::ClampSuggestion(-1.0) == doctest::Approx(vadcal::kMinSuggestion));
    CHECK(vadcal::ClampSuggestion(2.0) == doctest::Approx(vadcal::kMaxSuggestion));
    CHECK(vadcal::ClampSuggestion(std::numeric_limits<double>::quiet_NaN()) ==
          doctest::Approx(vadcal::kDefaultThreshold));
}

TEST_CASE("calibrate: a healthy room keeps the shipped default") {
    // Silence RMS 0.001 / peak 0.001, speech RMS 0.1 / peak 0.1: neither
    // penalty applies and the separation is comfortable.
    const vadcal::Suggestion s =
        vadcal::Calibrate(Stats(0.001, 0.001, 48000), Stats(0.1, 0.1, 48000));
    CHECK(s.vad_threshold == doctest::Approx(0.6));
    CHECK(s.verdict == vadcal::Verdict::Ok);
    CHECK_FALSE(s.quiet_speech_boost);
}

TEST_CASE("calibrate: quiet speech lowers the bar, warns, hints the boost") {
    // Speech RMS 0.003 (quiet mic): quiet penalty (0.02-0.003)/0.02 = 0.85
    // -> threshold 0.6 - 0.1275 = 0.4725; verdict TooQuiet, boost hinted.
    const vadcal::Suggestion s =
        vadcal::Calibrate(Stats(0.0005, 0.0002, 48000), Stats(0.003, 0.003, 48000));
    CHECK(s.vad_threshold == doctest::Approx(0.4725));
    CHECK(s.verdict == vadcal::Verdict::TooQuiet);
    CHECK(s.quiet_speech_boost);
}

TEST_CASE("calibrate: a loud noise floor raises the bar and warns") {
    // Silence RMS 0.03: noise penalty (0.03-0.005)/0.045 = 0.5556 ->
    // threshold 0.6 + 0.08333 = 0.68333; verdict TooNoisy.
    const vadcal::Suggestion s =
        vadcal::Calibrate(Stats(0.04, 0.03, 48000), Stats(0.3, 0.1, 48000));
    CHECK(s.vad_threshold == doctest::Approx(0.6833333333333333));
    CHECK(s.verdict == vadcal::Verdict::TooNoisy);
    CHECK_FALSE(s.quiet_speech_boost);
}

TEST_CASE("calibrate: clipping outranks the level verdicts") {
    // Speech peak at full scale; silence and speech levels otherwise fine.
    const vadcal::Suggestion s =
        vadcal::Calibrate(Stats(0.001, 0.001, 48000), Stats(1.0, 0.2, 48000));
    CHECK(s.verdict == vadcal::Verdict::Clipping);
    CHECK(s.vad_threshold == doctest::Approx(0.6));
}

TEST_CASE("calibrate: speech not above the noise ceiling is a refusal") {
    // Speech RMS 0.0005 below the silence peak 0.001: the user probably
    // never spoke - no write-worthy suggestion exists.
    const vadcal::Suggestion s =
        vadcal::Calibrate(Stats(0.001, 0.0008, 48000), Stats(0.0005, 0.0005, 48000));
    CHECK(s.verdict == vadcal::Verdict::NoSeparation);
    CHECK(s.vad_threshold == doctest::Approx(vadcal::kDefaultThreshold));
    CHECK_FALSE(s.quiet_speech_boost);
}

TEST_CASE("calibrate: empty segments resolve to the refusal verdict") {
    const vadcal::Suggestion s = vadcal::Calibrate(vadcal::SegmentStats{},
                                                    vadcal::SegmentStats{});
    CHECK(s.verdict == vadcal::Verdict::NoSeparation);
}

TEST_CASE("calibrate: suggestions always stay inside the clamp window") {
    // Grid invariant over extreme level combinations - the mapping's own
    // range is narrower, but the clamp guard must hold for every input.
    const double levels[] = {0.0, 0.0001, 0.001, 0.003, 0.01, 0.02, 0.05, 0.1, 0.3, 1.0};
    for (const double silence_rms : levels) {
        for (const double speech_rms : levels) {
            const vadcal::Suggestion s = vadcal::Calibrate(Stats(silence_rms, silence_rms, 100),
                                                            Stats(speech_rms, speech_rms, 100));
            CHECK(s.vad_threshold >= vadcal::kMinSuggestion);
            CHECK(s.vad_threshold <= vadcal::kMaxSuggestion);
            CHECK(std::isfinite(s.vad_threshold));
        }
    }
}

TEST_CASE("calibrate: every verdict has non-empty, distinct guidance") {
    const std::vector<vadcal::Verdict> verdicts = {
        vadcal::Verdict::Ok,       vadcal::Verdict::TooQuiet, vadcal::Verdict::TooNoisy,
        vadcal::Verdict::Clipping, vadcal::Verdict::NoSeparation};
    std::vector<std::string> seen;
    for (const vadcal::Verdict verdict : verdicts) {
        const std::string advice = vadcal::VerdictAdvice(verdict);
        CHECK_FALSE(advice.empty());
        for (const std::string& other : seen) {
            CHECK(advice != other);
        }
        seen.push_back(advice);
    }
}

// ---------------------------------------------------------------------------
// Apply-live seam: schema row, store round trip, engine push.
// ---------------------------------------------------------------------------

TEST_CASE("vad_threshold schema row is hot-applied (issue #49)") {
    bool found = false;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == "vad_threshold") {
            found = true;
            CHECK(entry.type == SettingsStore::Type::Double);
            CHECK(entry.default_value == doctest::Approx(0.6));
            CHECK(entry.min_value == doctest::Approx(0.0));
            CHECK(entry.max_value == doctest::Approx(1.0));
            // The calibration write path must apply live: the daemon's
            // SIGHUP reload pushes the value into the running engine
            // (DictationEngine::SetVadThreshold), so the schema's hot_apply
            // flag - the single source of truth for the TUI's
            // [applies now]/[restart] label - says live.
            CHECK(entry.hot_apply == true);
        }
    }
    REQUIRE(found);
}

TEST_CASE("a calibration write persists and reloads through the store") {
    const std::string path = lwf_test::TempPath("vadcal-store");
    std::remove(path.c_str());
    {
        ConfigManager config(path);
        CHECK(config.VadThreshold() == doctest::Approx(0.6f));
        config.SetVadThreshold(0.4725f);
        REQUIRE(config.Save());
    }
    {
        // The next process (or the reloaded daemon) reads the written bar.
        ConfigManager config(path);
        CHECK(config.VadThreshold() == doctest::Approx(0.4725f));
    }
    std::remove(path.c_str());
}

TEST_CASE("engine: SetVadThreshold applies to the very next scored window") {
    lwf_test::Harness h;
    ThresholdVad vad(0.5f);
    DictationEngine engine(h.capture, &vad, h.stt, h.pipeline, h.injector, h.fsm, h.clock,
                           h.sink, h.settings);

    engine.PostEvent(EngineEventType::PttPress);
    engine.ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::ARMED);

    // Below the 0.5 bar: the window scores silence, the session stays ARMED.
    h.capture.Append(Filled(512, 0.3f));
    // Issue #31: the drain point - the window sits in the transport ring
    // until an engine turn drains it (the worker's <=20 ms cadence in
    // production), so one turn makes this silence-score check real.
    engine.ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::ARMED);

    // The calibration write path, live: no restart, no re-construction.
    engine.SetVadThreshold(0.2f);
    CHECK(vad.threshold_set_count() == 1);
    CHECK(vad.threshold() == doctest::Approx(0.2f));

    // The same amplitude now clears the lowered bar on the NEXT window.
    h.capture.Append(Filled(512, 0.3f));
    engine.ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);
}

TEST_CASE("engine: SetVadThreshold on a null-VAD engine is a safe no-op") {
    lwf_test::Harness h;
    DictationEngine engine(h.capture, /*vad=*/nullptr, h.stt, h.pipeline, h.injector, h.fsm,
                           h.clock, h.sink, h.settings);
    // No provider threshold exists on this path (the null-VAD amplitude
    // heuristic floor is compile-time), so the call must simply be inert.
    engine.SetVadThreshold(0.3f);
    CHECK(engine.AudioLevel() == doctest::Approx(0.0f));
}
