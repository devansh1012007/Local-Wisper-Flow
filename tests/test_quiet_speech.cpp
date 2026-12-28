// Issue #22: the quiet_speech_boost speech ratio mixed 512-sample VAD
// windows (the numerator) with device callbacks (the denominator), so with
// 160-frame callbacks (the usual 10 ms period at 16 kHz) the ratio could
// never exceed 160/512 ~= 0.31 and the 0.15 boost threshold needed roughly
// 48% real speech, while without a VAD the ratio was always 0 and the boost
// never applied. Every case below drives the engine through ProcessOne on
// the test thread (no started worker, mirrors test_engine.cpp/test_streaming.cpp
// single-threaded convention) and observes the pcm the STT actually
// received, which is the only place the boost decision is observable.

#include "Fakes.h"

#include "EngineHarness.h"
#include "core/DictationEngine.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace lwf_test;

// Mirrors DictationEngine's kVadWindowSamples (private in the header): the
// engine reassembles device callbacks into 512-sample windows before the
// VAD scores them, and the whole point of these tests is that the boost
// ratio counts that window unit on both the numerator and the denominator.
constexpr std::size_t kVadSamples = 512;

// Quiet 220 Hz tone at 0.02 amplitude: RMS ~0.0141 sits between AudioGain's
// noise floor (0.002) and target (0.1), so NormalizeLoudness amplifies it
// (gain ~7, under the 12 cap) whenever the speech ratio clears the 0.15
// threshold - and leaves it untouched otherwise.
std::vector<float> QuietTone(std::size_t samples) {
    std::vector<float> pcm;
    pcm.reserve(samples);
    for (std::size_t i = 0; i < samples; ++i) {
        const double t = static_cast<double>(i) / 16000.0;
        pcm.push_back(static_cast<float>(0.02 * std::sin(2.0 * 3.14159265358979 * 220.0 * t)));
    }
    return pcm;
}

double RmsOf(const std::vector<float>& pcm) {
    if (pcm.empty()) {
        return 0.0;
    }
    double sum = 0.0;
    for (const float sample : pcm) {
        sum += static_cast<double>(sample) * static_cast<double>(sample);
    }
    return std::sqrt(sum / static_cast<double>(pcm.size()));
}

// The amplified buffer must be audibly louder than the feed without
// clipping past AudioGain's peak limit (0.95 -> RMS comfortably below 0.2).
void CheckBoosted(const std::vector<float>& original, const std::vector<float>& boosted) {
    const double before = RmsOf(original);
    const double after = RmsOf(boosted);
    CHECK(after > before * 2.0);
    CHECK(after < 0.2);
}

// STT fake that records the exact pcm it was handed. Mutex-guarded: with
// streaming on, segment transcriptions run on the StreamingDictator worker
// thread while the test thread reads the results after the session ends.
class RecordingPcmStt final : public IInferenceProvider {
public:
    std::string Transcribe(const std::vector<float>& pcm) override {
        Record(pcm);
        return "hello world";
    }

    std::string TranscribeWithPrompt(const std::vector<float>& pcm, const std::string&) override {
        Record(pcm);
        return "hello world";
    }

    std::string ProcessText(const std::string& text, const std::string&) override { return text; }

    std::vector<std::vector<float>> Transcribed() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return transcribed_;
    }

private:
    void Record(const std::vector<float>& pcm) {
        const std::lock_guard<std::mutex> lock(mutex_);
        transcribed_.push_back(pcm);
    }

    mutable std::mutex mutex_;
    std::vector<std::vector<float>> transcribed_;
};

enum class WindowVerdict { kSilence, kSpeech, kThrow };

// Scripted per-window VAD: the i-th scored window gets script_[i]; the last
// entry repeats once the script runs out. kThrow exercises the provider
// error path (the engine scores such a window as silence).
class WindowScriptVad final : public IVadProvider {
public:
    explicit WindowScriptVad(std::vector<WindowVerdict> script)
        : script_(std::move(script)) {}

    bool IsSpeech(const std::vector<float>&) override {
        const std::size_t index = calls_.fetch_add(1, std::memory_order_relaxed);
        const WindowVerdict verdict =
            index < script_.size()
                ? script_[index]
                : (script_.empty() ? WindowVerdict::kSpeech : script_.back());
        if (verdict == WindowVerdict::kThrow) {
            throw std::runtime_error("scripted vad failure");
        }
        return verdict == WindowVerdict::kSpeech;
    }

private:
    std::atomic<std::size_t> calls_{0};
    std::vector<WindowVerdict> script_;
};

std::vector<WindowVerdict> Repeat(std::vector<WindowVerdict> group, int times) {
    std::vector<WindowVerdict> script;
    script.reserve(group.size() * static_cast<std::size_t>(times));
    for (int i = 0; i < times; ++i) {
        script.insert(script.end(), group.begin(), group.end());
    }
    return script;
}

// Feeds the audio cut into the requested callback sizes (the final chunk
// may be shorter - the engine's reassembly must absorb any chunking) and
// ticks the engine after every callback the way the worker loop would.
void Feed(Harness& h, DictationEngine& engine, const std::vector<float>& audio,
          const std::vector<std::size_t>& chunk_sizes) {
    std::size_t offset = 0;
    std::size_t slot = 0;
    while (offset < audio.size()) {
        const std::size_t want = chunk_sizes.empty()
                                     ? audio.size()
                                     : chunk_sizes[slot % chunk_sizes.size()];
        const std::size_t take = std::min(want, audio.size() - offset);
        h.clock.Advance(static_cast<std::int64_t>(take) * 1000 / 16000);
        h.capture.Append(std::vector<float>(
            audio.begin() + static_cast<std::ptrdiff_t>(offset),
            audio.begin() + static_cast<std::ptrdiff_t>(offset + take)));
        engine.ProcessOne(0);
        offset += take;
        ++slot;
    }
}

// One press-to-talk session over `audio` (and the given VAD, or none),
// returning the pcm buffers the STT transcribed in call order.
std::vector<std::vector<float>> RunSession(IVadProvider* vad, const std::vector<float>& audio,
                                           const std::vector<std::size_t>& chunk_sizes,
                                           bool quiet_speech_boost) {
    Harness h;
    h.settings.quiet_speech_boost = quiet_speech_boost;
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, vad, stt, h.pipeline,
                                                    h.injector, h.fsm, h.clock, h.sink,
                                                    h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    Feed(h, *engine, audio, chunk_sizes);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    // Issue #25 interplay: the release arms the hangover tail; drain it so
    // the session (and its STT call) completes before the caller asserts.
    FinishReleaseHangover(h, *engine);
    return stt.Transcribed();
}

std::vector<std::vector<float>> RunScriptSession(const std::vector<WindowVerdict>& script,
                                                 const std::vector<std::size_t>& chunk_sizes,
                                                 bool quiet_speech_boost) {
    WindowScriptVad vad{script};
    return RunSession(&vad, QuietTone(script.size() * kVadSamples), chunk_sizes,
                      quiet_speech_boost);
}

}  // namespace

TEST_CASE("quiet speech boost applies to 160-frame callbacks at half speech windows") {
    // 15 speech / 15 silence windows: post-fix ratio 0.5, so the boost
    // applies at the 0.15 threshold. Pre-fix the ratio was 15 windows / 96
    // callbacks = 0.156 - the issue's "~50% real speech" scenario, where the
    // mixed units left the boost one rounding step from being skipped.
    const auto transcribed =
        RunScriptSession(Repeat({WindowVerdict::kSpeech, WindowVerdict::kSilence}, 15),
                         {160}, true);
    REQUIRE(transcribed.size() == 1);
    CheckBoosted(QuietTone(30 * kVadSamples), transcribed[0]);
}

TEST_CASE("quiet speech boost applies to 160-frame callbacks at two fifths speech windows") {
    // 12 speech / 18 silence windows: post-fix ratio 0.4 boosts the audio;
    // pre-fix it was 12 windows / 96 callbacks = 0.125 < 0.15, so the
    // boost was skipped - the discriminating red/green case for the unit
    // fix (any session under 48% real speech lost the boost pre-fix).
    const auto transcribed = RunScriptSession(
        Repeat({WindowVerdict::kSpeech, WindowVerdict::kSpeech, WindowVerdict::kSilence,
                WindowVerdict::kSilence, WindowVerdict::kSilence},
               6),
        {160}, true);
    REQUIRE(transcribed.size() == 1);
    CheckBoosted(QuietTone(30 * kVadSamples), transcribed[0]);
}

TEST_CASE("quiet speech boost ratio is independent of the device callback size") {
    // Same audio, same per-window VAD script (12 speech / 18 silence ->
    // ratio 0.4), three callback sizings: the reassembly must produce
    // identical windows, so the boost decision must be identical. Pre-fix
    // the 512-frame session boosted (12/30 = 0.4) while the 160-frame one
    // did not (12/96 = 0.125) - the callback size decided the boost, which
    // is exactly the reported bug.
    const auto script = Repeat({WindowVerdict::kSpeech, WindowVerdict::kSpeech,
                                WindowVerdict::kSilence, WindowVerdict::kSilence,
                                WindowVerdict::kSilence},
                               6);
    const std::vector<float> audio = QuietTone(script.size() * kVadSamples);

    const auto wide = RunScriptSession(script, {512}, true);
    REQUIRE(wide.size() == 1);
    CheckBoosted(audio, wide[0]);

    const auto narrow = RunScriptSession(script, {160}, true);
    REQUIRE(narrow.size() == 1);
    CheckBoosted(audio, narrow[0]);

    const auto mixed = RunScriptSession(script, {512, 160}, true);
    REQUIRE(mixed.size() == 1);
    CheckBoosted(audio, mixed[0]);
}

TEST_CASE("quiet speech boost applies without a VAD when the audio carries energy") {
    // 30 windows of quiet tone: every window crosses the null-VAD amplitude
    // floor, so the ratio is 1. Pre-fix a null-VAD session never counted a
    // speech window - the ratio stayed 0 and the boost never applied.
    const std::vector<float> audio = QuietTone(30 * kVadSamples);
    const auto transcribed = RunSession(nullptr, audio, {160}, true);
    REQUIRE(transcribed.size() == 1);
    CheckBoosted(audio, transcribed[0]);
}

TEST_CASE("quiet speech boost stays off without a VAD for silence") {
    const std::vector<float> silence(30 * kVadSamples, 0.0f);
    const auto transcribed = RunSession(nullptr, silence, {160}, true);
    REQUIRE(transcribed.size() == 1);
    CHECK(transcribed[0] == silence);
}

TEST_CASE("null-VAD ratio counts amplitude per window, not per session") {
    // Only 3 of 30 windows carry the quiet tone (ratio 0.1 < 0.15 -> no
    // boost). A whole-session "any energy -> speech" shortcut would score
    // 1.0 and boost; the per-window counting must drag the ratio below the
    // threshold. The full recording's RMS (0.0141 * sqrt(0.1) ~ 0.0045)
    // still clears AudioGain's 0.002 noise floor, so the ratio is the only
    // reason the boost can be off here.
    std::vector<float> audio(30 * kVadSamples, 0.0f);
    const std::vector<float> tone = QuietTone(3 * kVadSamples);
    std::copy(tone.begin(), tone.end(), audio.begin());
    const auto transcribed = RunSession(nullptr, audio, {512}, true);
    REQUIRE(transcribed.size() == 1);
    CHECK(transcribed[0] == audio);
}

TEST_CASE("all-speech VAD session boosts the quiet recording") {
    // Regression anchor for the ratio's ceiling: 30/30 windows speech ->
    // ratio 1. The 160-frame feed mirrors the issue's "cannot exceed ~0.31"
    // cap note: pre-fix the ratio was 30/96 = 0.3125, post-fix it is 1.0;
    // both clear 0.15, so this case guards the boost stays on, while the
    // two-fifths case above is the one that discriminates the fix.
    const std::vector<WindowVerdict> script(30, WindowVerdict::kSpeech);
    const std::vector<float> audio = QuietTone(30 * kVadSamples);

    const auto wide = RunScriptSession(script, {512}, true);
    REQUIRE(wide.size() == 1);
    CheckBoosted(audio, wide[0]);

    const auto narrow = RunScriptSession(script, {160}, true);
    REQUIRE(narrow.size() == 1);
    CheckBoosted(audio, narrow[0]);
}

TEST_CASE("provider-error windows count as scored silence in the ratio") {
    // Window 0 is speech, windows 1..9 throw: the engine scores provider
    // errors as silence, so the ratio is 1/10 = 0.1 < 0.15 and the boost
    // stays off. Dropping error windows from the denominator would give
    // 1/1 = 1 and boost - this pins the "window consumed and classified"
    // denominator semantics.
    std::vector<WindowVerdict> script(10, WindowVerdict::kThrow);
    script[0] = WindowVerdict::kSpeech;
    const std::vector<float> audio = QuietTone(10 * kVadSamples);
    const auto transcribed = RunScriptSession(script, {512}, true);
    REQUIRE(transcribed.size() == 1);
    CHECK(transcribed[0] == audio);
}

TEST_CASE("quiet speech boost is off by default") {
    const std::vector<WindowVerdict> script(30, WindowVerdict::kSpeech);
    const std::vector<float> audio = QuietTone(30 * kVadSamples);
    const auto transcribed = RunScriptSession(script, {512}, false);
    REQUIRE(transcribed.size() == 1);
    CHECK(transcribed[0] == audio);
}

TEST_CASE("streaming segment commit uses the same window-unit speech ratio") {
    // 48 (speech, silence) pairs + 23 trailing silence windows = 119
    // windows = 60928 samples, fed as 160-frame callbacks. The 23
    // inserted silence windows run 736 ms; joined by the final pair's
    // silence window they form the trailing 24-window, 768 ms pause
    // after a 3040 ms segment, so exactly one streaming segment commits
    // (ratio 48/119 = 0.4 -> boosted) and the StopAndTranscribe tail
    // claims the rest. Pre-fix the commit saw 48 windows / 381
    // callbacks = 0.125 and skipped the boost.
    Harness h;
    h.settings.quiet_speech_boost = true;
    auto script = Repeat({WindowVerdict::kSpeech, WindowVerdict::kSilence}, 48);
    script.insert(script.end(), 23, WindowVerdict::kSilence);
    WindowScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline,
                                                   h.injector, h.fsm, h.clock, h.sink,
                                                   h.settings);
    const std::vector<float> audio = QuietTone(script.size() * kVadSamples);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    Feed(h, *engine, audio, {160});
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    // Issue #25 interplay: the tail commits after the release window.
    FinishReleaseHangover(h, *engine);

    CHECK(engine->StreamedSegments() == 1);
    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 2);  // committed segment + tail
    CHECK(transcribed[0].size() + transcribed[1].size() == audio.size());
    CHECK(transcribed[0].size() > 30 * kVadSamples);  // >= 960 ms segment
    CHECK(transcribed[1].size() >= 11200);            // >= 700 ms tail claim
    CheckBoosted(audio, transcribed[0]);
    CheckBoosted(audio, transcribed[1]);
    CHECK_FALSE(h.injector.injected.empty());
}
