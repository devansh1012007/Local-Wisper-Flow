// Issue #51: trim silence before transcription. Leading and trailing silence
// adds latency, cloud cost and hallucinations, so (opt-in) the engine slices
// every STT-bound buffer to the recorded VAD speech span plus a head/tail
// pad. Two test layers here:
//
// 1. Pure slicing: SttTrimRange (EngineTypes.h) - the span/pad/clamp math,
//    the no-speech no-trim rule, the #33 tone-window interplay ordering and
//    the hangover-tail-beyond-pad cut, all with synthetic numbers.
// 2. Engine level: the one-shot StopAndTranscribe buffer, the release
//    hangover tail and the first streaming segment are sliced at the span
//    while the too-short gates stay on the raw recording. Every case drives
//    the engine through ProcessOne on the test thread (no started worker,
//    mirrors test_quiet_speech.cpp / test_streaming.cpp convention) and
//    observes the pcm the STT actually received.

#include "Fakes.h"

#include "EngineHarness.h"

#include "core/DictationEngine.h"
#include "core/EngineTypes.h"
#include "core/IToneFeedback.h"
#include "core/ToneGenerator.h"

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
#include <utility>
#include <vector>

namespace {

using namespace lwf_test;

// Mirrors DictationEngine's kVadWindowSamples (private): the reassembly unit
// the span is recorded in. At the harness capture's 16 kHz rate one window
// is 32 ms.
constexpr std::size_t kVadSamples = 512;
constexpr std::int64_t kPad150Ms = 150 * 16000 / 1000;  // 2400 samples

// Distinct constant per window so slice CONTENT assertions pin exactly
// which samples were dropped (a wrong trim of a full window lands on a
// different value).
float WindowValue(std::size_t window) {
    return 0.05f * static_cast<float>((window % 16) + 1);
}

std::vector<float> WindowAudio(std::size_t windows) {
    std::vector<float> pcm;
    pcm.reserve(windows * kVadSamples);
    for (std::size_t w = 0; w < windows; ++w) {
        pcm.insert(pcm.end(), kVadSamples, WindowValue(w));
    }
    return pcm;
}

enum class Verdict { kSilence, kSpeech };

// Scripted per-window VAD: the i-th popped window gets script_[i]; the last
// entry repeats once the script runs out (same shape as test_quiet_speech's
// WindowScriptVad, kept local so the file stays self-contained).
class ScriptVad final : public IVadProvider {
public:
    explicit ScriptVad(std::vector<Verdict> script) : script_(std::move(script)) {}

    bool IsSpeech(const std::vector<float>&) override {
        const std::size_t index = calls_.fetch_add(1, std::memory_order_relaxed);
        const Verdict verdict = index < script_.size() ? script_[index] : script_.back();
        return verdict == Verdict::kSpeech;
    }

private:
    std::atomic<std::size_t> calls_{0};
    std::vector<Verdict> script_;
};

std::vector<Verdict> Verdicts(std::size_t silence, std::size_t speech, std::size_t tail_silence) {
    std::vector<Verdict> script(silence, Verdict::kSilence);
    script.insert(script.end(), speech, Verdict::kSpeech);
    script.insert(script.end(), tail_silence, Verdict::kSilence);
    return script;
}

// STT fake that records the exact pcm it was handed. Mutex-guarded: with
// streaming on, the segment transcription runs on the StreamingDictator
// thread while the tail runs on the engine thread (sequentially, after
// Finish's drain), so the recording stays race-free for reads once the
// session ended (same contract as test_quiet_speech's RecordingPcmStt).
class RecordingPcmStt final : public IInferenceProvider {
public:
    std::string reply = "hello world";

    std::string Transcribe(const std::vector<float>& pcm) override {
        Record(pcm);
        return reply;
    }

    std::string TranscribeWithPrompt(const std::vector<float>& pcm, const std::string&) override {
        Record(pcm);
        return reply;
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

// Feeds window-aligned 512-sample chunks and ticks the engine after every
// callback the way the worker loop would (mirrors test_quiet_speech's
// Feed). `first_window` is the index of the first window this call feeds -
// consecutive calls must continue the numbering so WindowValue stays in
// sync with the raw position.
void FeedWindows(Harness& h, DictationEngine& engine, std::size_t windows,
                 std::size_t first_window = 0) {
    for (std::size_t w = 0; w < windows; ++w) {
        h.clock.Advance(32);
        h.capture.Append(std::vector<float>(kVadSamples, WindowValue(first_window + w)));
        engine.ProcessOne(0);
    }
}

// Feeds arbitrary `chunk_samples`-sized callbacks over `audio` (the final
// chunk may be shorter) and ticks the engine after every callback, like the
// worker loop would. The VAD window reassembly must absorb any chunking,
// so the span the trim slices at stays in absolute raw-window units no
// matter how the device sizes its callbacks.
void FeedAudio(Harness& h, DictationEngine& engine, const std::vector<float>& audio,
               std::size_t chunk_samples) {
    std::size_t offset = 0;
    while (offset < audio.size()) {
        const std::size_t take = std::min(chunk_samples, audio.size() - offset);
        h.clock.Advance(static_cast<std::int64_t>(take) * 1000 / 16000);
        h.capture.Append(std::vector<float>(
            audio.begin() + static_cast<std::ptrdiff_t>(offset),
            audio.begin() + static_cast<std::ptrdiff_t>(offset + take)));
        engine.ProcessOne(0);
        offset += take;
    }
}

// Quiet 220 Hz sine at 0.02 amplitude (mirrors test_quiet_speech's
// QuietTone): RMS ~0.0141 sits between AudioGain's noise floor (0.002) and
// target (0.1), so NormalizeLoudness amplifies it (gain ~7) whenever the
// speech ratio clears the 0.15 threshold - and leaves it untouched below.
std::vector<float> QuietSine(std::size_t samples) {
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

// One scripted push-to-talk session over `windows` windows, returning the
// pcm buffers STT transcribed in call order.
std::vector<std::vector<float>> RunScriptSession(const std::vector<Verdict>& script,
                                                  bool silence_trim, int pad_ms) {
    Harness h;
    h.settings.silence_trim_enabled = silence_trim;
    h.settings.silence_trim_pad_ms = pad_ms;
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                   h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, script.size());
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    // Issue #25 interplay: the release arms the hangover tail; drain it so
    // the session (and its STT call) completes before the caller asserts.
    FinishReleaseHangover(h, *engine);
    return stt.Transcribed();
}

class RecordingTones final : public IToneFeedback {
public:
    void Play(const ToneGenerator::ToneSpec& spec, double) override { specs.push_back(spec); }

    std::vector<ToneGenerator::ToneSpec> specs;
};

}  // namespace

// ---------------------------------------------------------------------------
// Pure slicing math (SttTrimRange, EngineTypes.h)
// ---------------------------------------------------------------------------

TEST_CASE("speech span with pads slices to first - pad .. last + pad") {
    const SpeechSpan span{2000, 6000};
    const auto kept = SttTrimRange(0, 10000, span, 0, 800);
    CHECK(kept.first == 1200);
    CHECK(kept.second == 6800);
}

TEST_CASE("pad reaches past the slice edges and clamps to the slice") {
    const SpeechSpan span{100, 200};
    const auto kept = SttTrimRange(0, 400, span, 0, 500);
    // first - pad < 0 and last + pad > 400: clamped, never inverted.
    CHECK(kept.first == 0);
    CHECK(kept.second == 400);
}

TEST_CASE("no speech span keeps the tone drop and the rest of the slice") {
    // #32 rescue shape: no speech window was ever scored, so there is no
    // boundary to trim at - only the #33 tone drop applies (and nothing at
    // all without a tone window).
    const SpeechSpan none{};
    const auto with_tone = SttTrimRange(0, 10000, none, 960, 2400);
    CHECK(with_tone.first == 960);
    CHECK(with_tone.second == 10000);
    const auto without_tone = SttTrimRange(0, 10000, none, 0, 2400);
    CHECK(without_tone.first == 0);
    CHECK(without_tone.second == 10000);
}

TEST_CASE("tone window bounds the padded head - the beep precedes speech") {
    // #33/#51 ordering: the beep sits at the raw head, before any speech
    // window, so the pad can never reach back into it. Speech right after
    // the tone keeps head = the tone drop; speech later than the tone
    // window + pad keeps its own padded head.
    const SpeechSpan right_after{960, 4000};
    const auto kept_after = SttTrimRange(0, 10000, right_after, 960, 2400);
    CHECK(kept_after.first == 960);  // max(960 - 2400, 0, 960) = the tone drop
    CHECK(kept_after.second == 6400);

    const SpeechSpan later{4000, 6000};
    const auto kept_later = SttTrimRange(0, 10000, later, 960, 2400);
    CHECK(kept_later.first == 1600);  // 4000 - 2400, past the tone window
    CHECK(kept_later.second == 8400);
}

TEST_CASE("hangover tail past the last speech window is trimmed beyond the pad") {
    // #25 interplay: audio after the last speech window exists by design
    // (the release hangover keeps the mic hot); the trim keeps pad of it
    // and cuts the rest.
    const SpeechSpan span{0, 2000};
    const auto kept = SttTrimRange(0, 10000, span, 0, 500);
    CHECK(kept.first == 0);
    CHECK(kept.second == 2500);  // 2000 + 500; the 7500 samples past it are cut
}

TEST_CASE("a tail slice past the whole span collapses to empty, never inverted") {
    // The last streaming segment case: the tail [5000, 9000) with the speech
    // span long before it - everything past last + pad is trimmed, and the
    // slice degenerates to empty rather than inverting.
    const SpeechSpan span{1000, 2000};
    const auto kept = SttTrimRange(5000, 9000, span, 0, 800);
    CHECK(kept.first == 5000);
    CHECK(kept.second == 5000);
}

TEST_CASE("zero pad keeps exactly the speech span; negative pad is clamped to zero") {
    const SpeechSpan span{1000, 2000};
    const auto zero = SttTrimRange(0, 10000, span, 0, 0);
    CHECK(zero.first == 1000);
    CHECK(zero.second == 2000);
    // A negative pad would cut INTO speech (first + |pad|) - treat as 0.
    const auto negative = SttTrimRange(0, 10000, span, 0, -300);
    CHECK(negative.first == 1000);
    CHECK(negative.second == 2000);
}

TEST_CASE("tone drop longer than the slice clamps to an empty slice") {
    // A session that ends inside the beep's window: the clamp consumes the
    // slice (mirrors the tone trim's legacy head clamp in SttTrimRange).
    const SpeechSpan span{};  // no speech scored yet
    const auto kept = SttTrimRange(0, 500, span, 960, 0);
    CHECK(kept.first == 500);
    CHECK(kept.second == 500);
}

TEST_CASE("interior slice bounds beat the span when the span lies outside") {
    // A mid-session slice (begin > 0, no tone window) whose span head is
    // far before it: the begin bound wins on the head, the span's padded
    // end trims the tail.
    const SpeechSpan span{1000, 3000};
    const auto kept = SttTrimRange(2000, 9000, span, 0, 1000);
    CHECK(kept.first == 2000);
    CHECK(kept.second == 4000);
}

TEST_CASE("silence trim pad clamp mirrors the schema range") {
    CHECK(ClampSilenceTrimPadMs(150) == 150);
    CHECK(ClampSilenceTrimPadMs(0) == 0);
    CHECK(ClampSilenceTrimPadMs(500) == 500);
    CHECK(ClampSilenceTrimPadMs(501) == 500);
    CHECK(ClampSilenceTrimPadMs(-1) == 0);
}

// ---------------------------------------------------------------------------
// Engine: the one-shot STT buffer
// ---------------------------------------------------------------------------

TEST_CASE("silence trim defaults are off with a 150 ms pad") {
    // EngineTypes must stay in lockstep with the schema rows
    // (silence_trim_enabled Bool default false; silence_trim_pad_ms Int
    // default 150, range 0-500) - the pinned schema shape lives in
    // tests/test_settings.cpp.
    const EngineSettings settings;
    CHECK(settings.silence_trim_enabled == false);
    CHECK(settings.silence_trim_pad_ms == 150);
}

TEST_CASE("over-range and negative pad values clamp at the engine seam") {
    // ClampSilenceTrimPadMs is pinned in the pure section above; this pins
    // the engine seam - SttBoundRange must feed the clamped pad into the
    // slice math (500 ms -> 8000 samples at 16 kHz; negative -> 0), not the
    // raw field value. Span [4096, 8192) of a 16384-sample recording.
    const auto script = Verdicts(8, 8, 16);
    const auto over = RunScriptSession(script, true, 9999);
    REQUIRE(over.size() == 1);
    // [max(0, 4096 - 8000), min(16384, 8192 + 8000)) = [0, 16192): an
    // unclamped 9999 ms pad would swallow the whole tail and hand STT the
    // full 16384.
    REQUIRE(over[0].size() == 16384 - 192);
    CHECK(over[0].front() == doctest::Approx(WindowValue(0)));
    CHECK(over[0].back() == doctest::Approx(WindowValue(31)));
    // A negative pad would cut INTO speech - treated as 0, so the buffer is
    // exactly the speech span.
    const auto negative = RunScriptSession(script, true, -300);
    REQUIRE(negative.size() == 1);
    REQUIRE(negative[0].size() == 8 * kVadSamples);
    CHECK(negative[0].front() == doctest::Approx(WindowValue(8)));
    CHECK(negative[0].back() == doctest::Approx(WindowValue(15)));
}

TEST_CASE("pad scales with the capture sample rate") {
    // 150 ms of padding must be converted with the capture's own rate: at
    // 8 kHz it is 1200 samples, not the 16 kHz 2400. Span [4096, 8192) of
    // the 8192-sample recording, so the head is the only discriminating
    // bound: [2896, 8192) vs a wrong-rate [1696, 8192).
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 150;
    h.capture.sample_rate.store(8000);
    const auto script = Verdicts(8, 8, 0);
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 16);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    REQUIRE(transcribed[0].size() == 8192 - 2896);
    // 2896 sits inside window 5 ([2560, 3072)); the head is mid-window.
    CHECK(transcribed[0].front() == doctest::Approx(WindowValue(5)));
    CHECK(transcribed[0].back() == doctest::Approx(WindowValue(15)));
}

TEST_CASE("leading-silence-heavy session hands STT the trimmed head") {
    // 8 silence windows (256 ms) then 8 speech windows. The span starts at
    // raw 4096; with the default 150 ms pad (2400 samples) the one-shot
    // buffer becomes [1696, 8192): the head trim is visible as a smaller
    // pcm AND as the exact sample values that survived.
    const auto script = Verdicts(8, 8, 0);
    const auto transcribed = RunScriptSession(script, true, 150);
    REQUIRE(transcribed.size() == 1);
    const std::vector<float>& pcm = transcribed[0];
    // 16 windows recorded (8192); the span starts at raw 4096, so with the
    // 150 ms pad (2400 samples) the buffer becomes [1696, 8192).
    REQUIRE(pcm.size() == 16 * kVadSamples - 1696);
    // 1696 lands inside silence window 3 ([1536, 2048), value 0.2).
    CHECK(pcm.front() == doctest::Approx(0.2f));
    // The first speech window starts at raw 4096 = pcm offset 2400.
    CHECK(pcm[2400] == doctest::Approx(WindowValue(8)));
    CHECK(pcm[2400 + kVadSamples - 1] == doctest::Approx(WindowValue(8)));
    CHECK(pcm.back() == doctest::Approx(WindowValue(15)));
}

TEST_CASE("silence trim off by default hands STT the full recording") {
    const auto script = Verdicts(8, 8, 0);
    const auto transcribed = RunScriptSession(script, false, 150);
    REQUIRE(transcribed.size() == 1);
    CHECK(transcribed[0].size() == 16 * kVadSamples);
}

TEST_CASE("span tracking survives non-window-aligned callback chunking") {
    // The raw anchor plumbing (StageVadSamples/PopVadWindow) must keep the
    // span in absolute 512-window units no matter how the device sizes its
    // callbacks: the same 8 silence + 8 speech session fed as 160-sample
    // chunks must trim to exactly the same raw bounds. A mis-anchored
    // leftover would shift the span and land the slice inside the wrong
    // windows, changing the surviving sample values.
    const auto script = Verdicts(8, 8, 0);
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 150;
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedAudio(h, *engine, WindowAudio(16), 160);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    // Same [1696, 8192) slice as the window-aligned feed above.
    REQUIRE(transcribed[0].size() == 16 * kVadSamples - 1696);
    CHECK(transcribed[0].front() == doctest::Approx(0.2f));  // window 3 value
    CHECK(transcribed[0].back() == doctest::Approx(WindowValue(15)));
}

TEST_CASE("trailing hangover silence past the pad is trimmed from the tail") {
    // 8 speech windows, release, then 15 silent windows (480 ms) inside a
    // 500 ms release hangover (#25) - the mic stays hot by design and the
    // silence lands in the recording; the trim keeps pad of it.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 150;
    h.settings.release_hangover_ms = 500;
    const auto script = Verdicts(0, 8, 15);
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 8);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load() == true);  // the hangover keeps the mic hot
    FeedWindows(h, *engine, 15, 8);  // windows 8..22: 480 ms of silence in the window
    FinishReleaseHangover(h, *engine);

    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    // Span [0, 4096): kept [0, 4096 + 2400) out of 11776 recorded samples -
    // exactly the speech plus the 150 ms pad; the remaining 330 ms of
    // hangover silence never reach STT. Raw 6495 sits inside window 12.
    REQUIRE(transcribed[0].size() == static_cast<std::size_t>(8 * kVadSamples + kPad150Ms));
    CHECK(transcribed[0].back() == doctest::Approx(WindowValue(12)));
}

TEST_CASE("zero pad trims the hangover tail to exactly the speech span") {
    // Same session with pad 0: the one-shot buffer is exactly [first, last)
    // - the words at both boundaries stay fully present (the first and last
    // speech windows open/close the pcm).
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    h.settings.release_hangover_ms = 500;
    const auto script = Verdicts(4, 8, 15);
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 12);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 15, 12);
    FinishReleaseHangover(h, *engine);

    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    REQUIRE(transcribed[0].size() == 8 * kVadSamples);
    CHECK(transcribed[0].front() == doctest::Approx(WindowValue(4)));
    CHECK(transcribed[0].back() == doctest::Approx(WindowValue(11)));
}

TEST_CASE("speech delivered inside the hangover window extends the span") {
    // #25 interplay, the opposite tail: the user keeps talking past the
    // release, so the last speech windows land INSIDE the hangover window.
    // The drain keeps scoring while the mic is hot (issue #31 moved the
    // chunk path onto the engine worker), so the span extends into the
    // tail and the trim keeps every spoken window - only a span frozen at
    // the release would cut the trailing words here.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    h.settings.release_hangover_ms = 500;
    const auto script = Verdicts(8, 12, 0);  // 16 pre-release + 4 tail speech
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 16);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load() == true);  // the hangover keeps the mic hot
    FeedWindows(h, *engine, 4, 16);  // 128 ms of speech inside the 500 ms window
    FinishReleaseHangover(h, *engine);

    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    // Span [4096, 10240) of the 10240-sample recording: the whole tail
    // (windows 16..19) is span, so pad 0 still keeps it - a span frozen at
    // the release point would have handed STT only [4096, 8192).
    REQUIRE(transcribed[0].size() == 12 * kVadSamples);
    CHECK(transcribed[0].front() == doctest::Approx(WindowValue(8)));
    CHECK(transcribed[0].back() == doctest::Approx(WindowValue(19)));
}

TEST_CASE("vad-never-fires rescue session is not trimmed") {
    // #32 interplay: a quiet voice that never crosses the VAD threshold
    // transcribes anyway - and with no speech window scored there is no
    // span to trim at, so the whole recording still reaches STT even with
    // trimming enabled.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    ScriptVad vad{Verdicts(10, 0, 0)};  // the VAD never fires
    FakeStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 10);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    REQUIRE(stt.received_pcm.size() == 1);
    CHECK(stt.received_pcm[0].size() == 10 * kVadSamples);
    CHECK(HasStatus(h.sink.statuses, "no vad speech; transcribing audio anyway"));
    REQUIRE(h.injector.injected.size() == 1);
}

TEST_CASE("too-short discard still runs on the raw recording with trimming on") {
    // The min_tap_samples gate must keep seeing the RAW recording - a
    // trimmed-away silence must not rescue a tap that is too short to
    // transcribe.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    h.settings.min_hold_ms = 50;  // let the tap gate be the one that fires
    ScriptVad vad{Verdicts(0, 1, 0)};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 1);  // 512 samples < min_tap_samples (1600)
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    CHECK(HasStatus(h.sink.statuses, "tap ignored: recording too short"));
    CHECK(stt.Transcribed().empty());
    CHECK(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("min_hold gate still discards a too-short raw hold with trimming on") {
    // The other too-short gate: a 224 ms hold (7 windows) clears
    // min_tap_samples but sits under the default min_hold_ms (250), and the
    // wall-clock hold is exactly what the gate measures - trimming cannot
    // rescue it because the gate runs on the raw session before any slicing.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    ScriptVad vad{Verdicts(0, 7, 0)};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 7);  // 224 ms hold, 3584 samples > min_tap
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    CHECK(HasStatus(h.sink.statuses, "tap ignored: shorter than min_hold_ms"));
    CHECK(stt.Transcribed().empty());
    CHECK(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("quiet-speech ratio still sees the raw recording with trimming on") {
    // 18 silence + 2 speech windows of a quiet sine: the raw session ratio
    // is 2/20 = 0.1, under the 0.15 boost threshold, so NormalizeLoudness
    // leaves the buffer alone and STT receives the exact trimmed slice of
    // the original samples. The trimmed content is pure speech - a ratio
    // computed on the sliced pcm would be 1.0 and amplify it, which is
    // exactly what this pin forbids (the boost's contract stays on the raw
    // audio, same as the too-short gates).
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    h.settings.quiet_speech_boost = true;
    ScriptVad vad{Verdicts(18, 2, 0)};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedAudio(h, *engine, QuietSine(20 * kVadSamples), kVadSamples);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    const std::vector<float> audio = QuietSine(20 * kVadSamples);
    const std::vector<float> expected(audio.begin() + 18 * static_cast<std::ptrdiff_t>(kVadSamples),
                                      audio.end());
    REQUIRE(transcribed[0].size() == expected.size());
    CHECK(transcribed[0] == expected);  // bit-exact: the boost never touched it
}

TEST_CASE("trimming does not disable the quiet-speech boost on the sliced pcm") {
    // The other side of the interplay: with the raw ratio over the 0.15
    // threshold (8 speech / 8 silence = 0.5) the boost still amplifies - and
    // it amplifies the SLICED buffer, so STT gets the trimmed speech, boosted.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    h.settings.quiet_speech_boost = true;
    ScriptVad vad{Verdicts(8, 8, 0)};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedAudio(h, *engine, QuietSine(16 * kVadSamples), kVadSamples);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    // The slice is exactly the speech span, then amplified (RMS 0.0141 ->
    // ~0.1, gain ~7 under the 12 cap) - comfortably past a 2x delta.
    REQUIRE(transcribed[0].size() == 8 * kVadSamples);
    const std::vector<float> audio = QuietSine(16 * kVadSamples);
    const std::vector<float> expected(audio.begin() + 8 * static_cast<std::ptrdiff_t>(kVadSamples),
                                      audio.end());
    CHECK(RmsOf(transcribed[0]) > 2.0 * RmsOf(expected));
    CHECK(RmsOf(transcribed[0]) < 0.2);  // below AudioGain's peak limit
}

TEST_CASE("null-vad session trims at the amplitude-window span") {
    // Without a VAD the span comes from the amplitude-floor windows (the
    // same unit the quiet-speech ratio uses): 8 silent windows then 8
    // windows of 0.05 amplitude (above kVadAmplitudeFloor) trim to the
    // voiced windows with the pad around them.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, nullptr, stt, h.pipeline,
                                                    h.injector, h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    // 8 windows of silence, then 8 windows of above-floor audio.
    for (int w = 0; w < 8; ++w) {
        h.clock.Advance(32);
        h.capture.Append(std::vector<float>(kVadSamples, 0.0f));
        engine->ProcessOne(0);
    }
    for (int w = 0; w < 8; ++w) {
        h.clock.Advance(32);
        h.capture.Append(std::vector<float>(kVadSamples, 0.05f));
        engine->ProcessOne(0);
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    // The amplitude speech span is [4096, 8192) - trimmed exactly with pad 0.
    REQUIRE(transcribed[0].size() == 8 * kVadSamples);
    CHECK(transcribed[0].front() == doctest::Approx(0.05f));
    CHECK(transcribed[0].back() == doctest::Approx(0.05f));
}

TEST_CASE("tone window and silence trim combine: pad never eats into the beep") {
    // #33 interplay, engine level: sound enabled + tone feedback attached,
    // speech right after the captured beep. The beep's 960-sample window
    // bounds the padded head, so with a 150 ms pad the STT buffer starts
    // exactly at the tone drop - all scored (post-beep) samples kept, none
    // of the beep.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 150;
    ScriptVad vad{Verdicts(0, 20, 0)};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    RecordingTones tones;
    engine->SetToneFeedback(&tones);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, 10);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(tones.specs.size() == 2);  // the start tone played: the window is armed
    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 1);
    // 10 chunks = 5120 samples; the beep eats the first 960 (512 from
    // chunk 1, 448 from chunk 2), leaving 4160 scored samples. All windows
    // score speech, so the span is [960, 5056) and the pad cannot pull the
    // head back past the beep: [960, min(5120, 5056 + 2400)) = [960, 5120).
    REQUIRE(transcribed[0].size() == 5120 - 960);
    // Sample 960 sits inside chunk 2 (values of window 1): the head is the
    // tone drop, mid-chunk, not a chunk boundary.
    CHECK(transcribed[0].front() == doctest::Approx(WindowValue(1)));
    CHECK(transcribed[0].back() == doctest::Approx(WindowValue(9)));
}

// ---------------------------------------------------------------------------
// Engine: the streaming egress points
// ---------------------------------------------------------------------------

TEST_CASE("first streamed segment is trimmed at the span; the tail keeps only the pad") {
    // 8 leading-silence windows, 100 speech windows, 30 trailing-silence
    // windows: the pause after the speech commits ONE streaming segment
    // (the first - a session-head slice), and the release tail is the last
    // segment. With trimming on the segment starts at first - pad and the
    // tail ends at last + pad.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 150;
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    const auto script = Verdicts(8, 100, 30);
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, script.size());
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(engine->StreamedSegments() == 1);
    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 2);  // committed first segment + tail
    // First segment: raw [0, 55296) trimmed to [4096 - 2400, 55296).
    REQUIRE(transcribed[0].size() ==
            static_cast<std::size_t>(108 * kVadSamples - 1696));
    CHECK(transcribed[0].front() == doctest::Approx(0.2f));  // window 3 value at raw 1696
    // Tail: raw [55296, 70656) trimmed to [55296, 55296 + 2400).
    REQUIRE(transcribed[1].size() == static_cast<std::size_t>(kPad150Ms));
    CHECK(transcribed[1].front() == doctest::Approx(WindowValue(108)));
    REQUIRE_FALSE(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("streaming with trimming disabled keeps the legacy segment shapes") {
    // The same session with the trim off: the first segment spans the full
    // [0, silence_start) and the tail claims everything past the commit.
    Harness h;
    h.settings.silence_trim_enabled = false;
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    const auto script = Verdicts(8, 100, 30);
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, script.size());
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(engine->StreamedSegments() == 1);
    const auto transcribed = stt.Transcribed();
    REQUIRE(transcribed.size() == 2);
    // Legacy shapes: segment [0, 55296) and the tail [55296, 70656).
    REQUIRE(transcribed[0].size() == static_cast<std::size_t>(108 * kVadSamples));
    REQUIRE(transcribed[1].size() == static_cast<std::size_t>(30 * kVadSamples));
    CHECK(transcribed[0].size() + transcribed[1].size() ==
          static_cast<std::size_t>(138 * kVadSamples));
}

TEST_CASE("over-trimmed streaming tail collapses to an empty last segment") {
    // The same session with pad 0: the speech span ends exactly at the
    // commit boundary (the segment trim's tail equals silence_start), so
    // the release tail [55296, 70656) is entirely past span end + pad and
    // collapses to an empty slice. The engine must survive that: the empty
    // tail makes no extra STT call, Finish joins on the committed segment's
    // partial and the session still injects the streamed text.
    Harness h;
    h.settings.silence_trim_enabled = true;
    h.settings.silence_trim_pad_ms = 0;
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    const auto script = Verdicts(8, 100, 30);
    ScriptVad vad{script};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline, h.injector,
                                                    h.fsm, h.clock, h.sink, h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    FeedWindows(h, *engine, script.size());
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(engine->StreamedSegments() == 1);
    const auto transcribed = stt.Transcribed();
    // One STT call only - the committed first segment, trimmed to the span
    // [4096, 55296); the tail contributed no audio and no call.
    REQUIRE(transcribed.size() == 1);
    REQUIRE(transcribed[0].size() == 100 * kVadSamples);
    CHECK(transcribed[0].front() == doctest::Approx(WindowValue(8)));
    CHECK(transcribed[0].back() == doctest::Approx(WindowValue(107)));
    REQUIRE_FALSE(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}
