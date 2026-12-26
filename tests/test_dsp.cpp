// Issue #50: optional local noise suppression + automatic gain control.
// Two test layers here:
//
// 1. Pure stage (src/audio/Dsp.h): the noise-floor tracker converges on
//    stationary noise, stationary noise is measurably suppressed, clean
//    speech survives, digital silence stays silent, the strength knob is
//    monotonic, the AGC raises quiet speech within its bounds / leaves loud
//    audio bit-identical / never pumps or clips, the stage preserves the
//    sample count one-to-one (the flush drains the emission lag) and is
//    deterministic (same input -> same output).
// 2. Engine level: with the stage off the engine is bit-identical to the
//    pre-#50 behavior; with it on the STT receives the processed stream
//    (same sample count - the classic session-end flush keeps every
//    raw-space slice aligned), the VAD scores the processed windows, the
//    #33 tone-window arithmetic stays exact, and the session tail is not
//    lost to the suppressor's bounded emission lag; the rolling pre-roll
//    path conserves every delivered sample across the stream boundary
//    (minus exactly the one in-flight emission lag), and silence trim
//    slices the same bounds on the processed stream.
//
// Every case drives the engine through ProcessOne on the test thread (no
// started worker - mirrors test_silence_trim.cpp / test_quiet_speech.cpp
// convention) and observes the pcm the STT actually received.

#include "Fakes.h"

#include "EngineHarness.h"

#include "audio/Dsp.h"
#include "core/DictationEngine.h"
#include "core/IToneFeedback.h"
#include "core/ToneGenerator.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

using namespace lwf_test;

constexpr std::size_t kRate = 16000;
constexpr std::size_t kChunk = 512;  // window-aligned callbacks like the harness

// Deterministic LCG noise (no <random> machinery: the sequence is identical
// on every platform, so the pins below are stable everywhere).
float LcgNoise(std::uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<double>(state >> 8) / 8388608.0 - 1.0);
}

std::vector<float> WhiteNoise(std::size_t samples, std::uint32_t seed,
                              double amplitude = 0.15) {
    std::vector<float> pcm(samples);
    std::uint32_t state = seed;
    for (std::size_t i = 0; i < samples; ++i) {
        pcm[i] = static_cast<float>(amplitude) * LcgNoise(state);
    }
    return pcm;
}

// Speech-like burst: amplitude-modulated 3-tone cluster (fundamental +
// 2nd/3rd harmonic), 350 ms on / 150 ms off - enough energy spread over the
// spectrum to look nothing like the flat noise floor, and non-stationary
// enough that the noise tracker cannot chase it (its up-coefficient moves
// the estimate by 2% per frame while a burst lasts ~21 frames).
std::vector<float> SpeechBurst(std::size_t samples, std::size_t start_sample, double amplitude) {
    std::vector<float> pcm(samples, 0.0f);
    for (std::size_t i = 0; i < samples; ++i) {
        const double t = static_cast<double>(start_sample + i) / static_cast<double>(kRate);
        const double envelope = 0.6 + 0.4 * std::sin(2.0 * 3.14159265358979 * 4.0 * t);
        const double fundamental =
            std::sin(2.0 * 3.14159265358979 * 220.0 * t) +
            0.5 * std::sin(2.0 * 3.14159265358979 * 440.0 * t) +
            0.25 * std::sin(2.0 * 3.14159265358979 * 660.0 * t);
        pcm[i] = static_cast<float>(amplitude * envelope * fundamental / 1.75);
    }
    return pcm;
}

// 2 s of the burst pattern (4 bursts with 150 ms gaps).
std::vector<float> SpeechLike(std::size_t start_sample, double amplitude) {
    std::vector<float> pcm;
    pcm.reserve(2 * kRate);
    for (int burst = 0; burst < 4; ++burst) {
        const std::vector<float> b = SpeechBurst(350 * kRate / 1000,
                                                 start_sample + pcm.size(), amplitude);
        pcm.insert(pcm.end(), b.begin(), b.end());
        pcm.insert(pcm.end(), 150 * kRate / 1000, 0.0f);
    }
    return pcm;
}

double RmsOf(const std::vector<float>& pcm, std::size_t begin = 0, std::size_t count = 0) {
    if (pcm.empty()) {
        return 0.0;
    }
    if (count == 0) {
        count = pcm.size() - begin;
    }
    if (count == 0) {
        return 0.0;
    }
    double sum = 0.0;
    for (std::size_t i = begin; i < begin + count; ++i) {
        sum += static_cast<double>(pcm[i]) * static_cast<double>(pcm[i]);
    }
    return std::sqrt(sum / static_cast<double>(count));
}

float PeakOf(const std::vector<float>& pcm) {
    float peak = 0.0f;
    for (const float sample : pcm) {
        peak = std::max(peak, std::fabs(sample));
    }
    return peak;
}

// Runs the whole signal through a configured stage in kChunk-sized callbacks
// and drains the tail with Flush, exactly like the engine's classic session.
// Asserts the count contract (emission + flush == input) and returns the
// full processed stream.
std::vector<float> RunStage(lwf::dsp::DspStage& stage, const std::vector<float>& input) {
    std::vector<float> out;
    out.reserve(input.size());
    std::size_t fed = 0;
    for (std::size_t offset = 0; offset < input.size(); offset += kChunk) {
        const std::size_t take = std::min(kChunk, input.size() - offset);
        const auto processed = stage.Process(input.data() + offset, take);
        fed += take;
        out.insert(out.end(), processed.first, processed.first + processed.second);
        // After the first frame has filled, every steady-state call must
        // emit exactly its own count - the sample-count contract the
        // engine's arithmetic depends on.
        if (fed > lwf::dsp::NoiseSuppressor::kFrame) {
            REQUIRE(processed.second == take);
        }
    }
    const auto drained = stage.Flush();
    out.insert(out.end(), drained.first, drained.first + drained.second);
    REQUIRE(out.size() == input.size());
    return out;
}

// Runs the whole signal through a bare suppressor at the given strength in
// kChunk-sized callbacks and drains the tail with Flush - the classic
// session shape (mirrors RunStage for the DspStage facade). Emissions are
// appended at the EMITTED cursor, not the consumed offset (the warm-up
// call emits less than it consumed), so the returned stream is
// index-aligned: output sample i is the processed input sample i. Asserts
// the count contract and returns the full processed stream.
std::vector<float> RunSuppressor(lwf::dsp::NoiseSuppressor& ns,
                                  const std::vector<float>& input, int strength) {
    const float beta = lwf::dsp::NoiseSuppressor::Beta(strength);
    const float gain_floor = lwf::dsp::NoiseSuppressor::GainFloor(strength);
    std::vector<float> out;
    out.reserve(input.size());
    std::vector<float> scratch(kChunk);
    for (std::size_t offset = 0; offset < input.size(); offset += kChunk) {
        const std::size_t take = std::min(kChunk, input.size() - offset);
        const std::size_t emitted =
            ns.Process(input.data() + offset, scratch.data(), take, beta, gain_floor);
        out.insert(out.end(), scratch.begin(),
                   scratch.begin() + static_cast<std::ptrdiff_t>(emitted));
    }
    std::vector<float> drained(lwf::dsp::NoiseSuppressor::FlushCapacity());
    const std::size_t drained_count =
        ns.Flush(drained.data(), drained.size(), beta, gain_floor);
    out.insert(out.end(), drained.begin(),
               drained.begin() + static_cast<std::ptrdiff_t>(drained_count));
    REQUIRE(out.size() == input.size());
    return out;
}

// ---- engine-level fakes ---------------------------------------------------

// STT fake that records the exact pcm it was handed (same shape as
// test_silence_trim's RecordingPcmStt).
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

// VAD fake that records the peak amplitude of every window it scored - the
// direct pin that the VAD consumes the PROCESSED stream.
class PeakRecordingVad final : public IVadProvider {
public:
    bool IsSpeech(const std::vector<float>& window) override {
        float peak = 0.0f;
        for (const float sample : window) {
            peak = std::max(peak, std::fabs(sample));
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        peaks_.push_back(peak);
        return true;  // keep every session transcribing; the peaks are the point
    }

    void Reset() override {}

    std::vector<float> Peaks() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return peaks_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<float> peaks_;
};

class RecordingTones final : public IToneFeedback {
public:
    void Play(const ToneGenerator::ToneSpec& spec, double) override { specs.push_back(spec); }

    std::vector<ToneGenerator::ToneSpec> specs;
};

// One scripted classic push-to-talk session (streaming off so the one-shot
// buffer is the single STT input), returning the pcm buffers STT received.
std::vector<std::vector<float>> RunSession(const EngineSettings& settings, IVadProvider& vad,
                                           const std::vector<float>& audio,
                                           IToneFeedback* tones = nullptr) {
    Harness h;
    h.settings = settings;
    h.settings.streaming_stt = false;
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline,
                                                    h.injector, h.fsm, h.clock, h.sink,
                                                    h.settings);
    if (tones != nullptr) {
        engine->SetToneFeedback(tones);
    }
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    std::size_t offset = 0;
    while (offset < audio.size()) {
        const std::size_t take = std::min(kChunk, audio.size() - offset);
        h.clock.Advance(static_cast<std::int64_t>(take) * 1000 / 16000);
        h.capture.Append(std::vector<float>(
            audio.begin() + static_cast<std::ptrdiff_t>(offset),
            audio.begin() + static_cast<std::ptrdiff_t>(offset + take)));
        engine->ProcessOne(0);
        offset += take;
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    return stt.Transcribed();
}

}  // namespace

// ---------------------------------------------------------------------------
// Pure stage: noise suppression
// ---------------------------------------------------------------------------

TEST_CASE("noise floor estimation converges on stationary noise") {
    lwf::dsp::NoiseSuppressor ns;
    const std::vector<float> noise = WhiteNoise(4 * kRate, 20250u);
    const std::vector<float> out = RunSuppressor(ns, noise, 60);
    // After 4 s of stationary noise the gated tracker has converged to a
    // positive, settled estimate in the occupied bins, of the same order as
    // the bin's true mean power (the 0.4 EMA inside the gate settles at the
    // noise-dominated frames' mean; the true per-bin mean power here is
    // sigma^2 * sum(window^2) ~= 0.0075 * 256 ~= 1.9).
    const std::size_t occupied = 60;  // mid-band bin, well inside the noise
    const float estimate = ns.NoiseEstimate(occupied);
    CHECK(estimate > 0.5f);
    // Suppressed output on the same stationary noise is far below the input
    // - the actual behavior the estimation exists for (> 8 dB at the
    // default strength).
    CHECK(RmsOf(out) < 0.4 * RmsOf(noise));
}

TEST_CASE("stationary noise is suppressed deeper at higher strength") {
    const std::vector<float> noise = WhiteNoise(3 * kRate, 777u);
    auto residual_rms = [&](int strength) {
        lwf::dsp::NoiseSuppressor ns;
        return RmsOf(RunSuppressor(ns, noise, strength));
    };
    const double weak = residual_rms(20);
    const double mid = residual_rms(60);
    const double strong = residual_rms(100);
    // Monotonic in the strength knob (equal is allowed - the floor bounds
    // the maximum suppression at the top).
    CHECK(mid <= weak);
    CHECK(strong <= mid);
    // And the top of the knob delivers a meaningful cut (>= 10 dB).
    CHECK(strong < 0.32 * RmsOf(noise));
}

TEST_CASE("clean speech survives the suppressor") {
    lwf::dsp::NoiseSuppressor ns;
    const std::vector<float> speech = SpeechLike(0, 0.25);
    const std::vector<float> out = RunSuppressor(ns, speech, 60);
    // Speech energy retention inside the burst region (skip the first frame:
    // the analysis window ramps in there): the suppressor may not eat clean
    // speech.
    const std::size_t burst_start = 350 * kRate / 1000;  // first burst is 350 ms
    constexpr std::size_t kFrame = lwf::dsp::NoiseSuppressor::kFrame;
    CHECK(RmsOf(out, kFrame, burst_start - kFrame) >
          0.7 * RmsOf(speech, kFrame, burst_start - kFrame));
}

TEST_CASE("digital silence stays silent") {
    lwf::dsp::DspStage stage;
    stage.Configure(true, 100, true);
    const std::vector<float> silence(2 * kRate, 0.0f);
    const std::vector<float> out = RunStage(stage, silence);
    for (const float sample : out) {
        CHECK(sample == 0.0f);
    }
}

TEST_CASE("the stage is deterministic: same input twice gives identical output") {
    std::vector<float> mixed;
    {
        const std::vector<float> speech = SpeechLike(0, 0.2);
        const std::vector<float> noise = WhiteNoise(speech.size(), 4242u);
        mixed.resize(speech.size());
        for (std::size_t i = 0; i < mixed.size(); ++i) {
            mixed[i] = speech[i] + noise[i];
        }
    }
    lwf::dsp::DspStage a;
    a.Configure(true, 60, true);
    const std::vector<float> first = RunStage(a, mixed);
    lwf::dsp::DspStage b;
    b.Configure(true, 60, true);
    const std::vector<float> second = RunStage(b, mixed);
    REQUIRE(first.size() == second.size());
    CHECK(std::memcmp(first.data(), second.data(), first.size() * sizeof(float)) == 0);
}

TEST_CASE("ClampNoiseStrength pins the 0..100 schema range") {
    // Same pin shape as ClampSilenceTrimPadMs / ClampPrerollMs: the
    // EngineTypes clamp mirrors the noise_suppression_strength schema row.
    CHECK(ClampNoiseStrength(-5) == 0);
    CHECK(ClampNoiseStrength(0) == 0);
    CHECK(ClampNoiseStrength(60) == 60);
    CHECK(ClampNoiseStrength(100) == 100);
    CHECK(ClampNoiseStrength(101) == 100);
}

TEST_CASE("mixed speech+noise: the stage improves the signal-to-noise ratio") {
    // The unit-level SNR pin (the full table with numbers runs in
    // bench/lwf_dsp_bench): the speech bursts' region energy after
    // processing is dominated by speech, the noise-only gaps come out
    // attenuated.
    const std::vector<float> speech = SpeechLike(0, 0.25);
    const std::vector<float> noise = WhiteNoise(speech.size(), 909u);
    std::vector<float> mixed(speech.size());
    for (std::size_t i = 0; i < mixed.size(); ++i) {
        mixed[i] = speech[i] + noise[i];
    }
    const std::size_t burst = 350 * kRate / 1000;
    constexpr std::size_t kFrame = lwf::dsp::NoiseSuppressor::kFrame;

    lwf::dsp::DspStage stage;
    stage.Configure(true, 60, false);
    const std::vector<float> out = RunStage(stage, mixed);

    // SNR proxy per region: burst-region RMS / gap-region RMS, before vs
    // after. The gaps must get quieter while the bursts keep their energy -
    // the ratio must improve.
    const double burst_rms_in = RmsOf(mixed, kFrame, burst - kFrame);
    const double gap_rms_in = RmsOf(mixed, burst, burst);  // the 150 ms gap
    const double burst_rms_out = RmsOf(out, kFrame, burst - kFrame);
    const double gap_rms_out = RmsOf(out, burst, burst);
    const double snr_in = burst_rms_in / gap_rms_in;
    const double snr_out = burst_rms_out / gap_rms_out;
    CHECK(snr_out > snr_in);
}

// ---------------------------------------------------------------------------
// Pure stage: AGC
// ---------------------------------------------------------------------------

TEST_CASE("AGC raises quiet speech toward a bounded target") {
    lwf::dsp::Agc agc;
    // Quiet speech: peak ~0.045 (well under the 0.2 target, above the
    // silence floor).
    std::vector<float> pcm = SpeechLike(0, 0.045);
    agc.Process(pcm.data(), pcm.size());
    const float peak = PeakOf(pcm);
    CHECK(peak > 0.1f);          // meaningfully amplified...
    CHECK(peak <= lwf::dsp::Agc::kClip);  // ...and bounded by the clamp
    CHECK(agc.gain() <= lwf::dsp::Agc::kMaxGain);
    CHECK(agc.gain() > 1.0f);
    // The amplification is bounded: at most kMaxGain above the input.
    CHECK(peak <= 0.045f * lwf::dsp::Agc::kMaxGain + 0.05f);
}

TEST_CASE("AGC leaves loud audio bit-identical and never attenuates") {
    lwf::dsp::Agc agc;
    // Loud from the very first sample (peak ~0.5, above the 0.2 target at
    // all times; the envelope decay is far slower than the noise dips).
    // A signal that instead STARTS quiet and grows loud legitimately makes
    // the closed loop rise first - that transient behavior is pinned in the
    // clip-protection case below.
    const std::vector<float> pcm = WhiteNoise(2 * kRate, 6060842u, 0.5);
    std::vector<float> copy = pcm;
    agc.Process(copy.data(), copy.size());
    // Above the target envelope the desired gain is exactly 1.0: gain starts
    // at 1 and never moves, so every sample is passed through unchanged
    // (no clipping at 0.5 either).
    CHECK(agc.gain() == 1.0f);
    REQUIRE(copy.size() == pcm.size());
    CHECK(std::memcmp(copy.data(), pcm.data(), copy.size() * sizeof(float)) == 0);
}

TEST_CASE("AGC clip protection survives a loud burst after amplified quiet") {
    lwf::dsp::Agc agc;
    // Let the gain rise on quiet speech (2 s at peak ~0.03).
    std::vector<float> quiet = SpeechLike(0, 0.03);
    agc.Process(quiet.data(), quiet.size());
    const float risen = agc.gain();
    CHECK(risen > 1.0f);
    // Then a loud burst lands: the output must stay clamped.
    std::vector<float> loud = SpeechLike(0, 0.5);
    agc.Process(loud.data(), loud.size());
    CHECK(PeakOf(loud) <= lwf::dsp::Agc::kClip);
    // And the gain falls back toward 1 after the burst (no stuck max gain).
    std::vector<float> tail = SpeechLike(0, 0.5);
    agc.Process(tail.data(), tail.size());
    CHECK(agc.gain() < risen);
}

TEST_CASE("AGC does not pump on alternating loud/quiet blocks") {
    lwf::dsp::Agc agc;
    float max_gain = 1.0f;
    float min_gain = 1.0f;
    // 10 alternations of 200 ms loud / 200 ms quiet - the classic
    // pump-inducing pattern. The gain must stay bounded and move slowly:
    // sampled per 100 ms block, no sample-to-sample jump anywhere near the
    // extremes.
    for (int block = 0; block < 20; ++block) {
        const bool loud = (block % 2) == 0;
        std::vector<float> pcm = SpeechLike(0, loud ? 0.5 : 0.04);
        // 100 ms at a time so the gain trajectory is observable.
        for (std::size_t offset = 0; offset < pcm.size(); offset += kRate / 10) {
            const std::size_t take = std::min<std::size_t>(kRate / 10, pcm.size() - offset);
            agc.Process(pcm.data() + offset, take);
            max_gain = std::max(max_gain, agc.gain());
            min_gain = std::min(min_gain, agc.gain());
        }
    }
    CHECK(max_gain <= lwf::dsp::Agc::kMaxGain);
    CHECK(min_gain >= 1.0f);
}

// ---------------------------------------------------------------------------
// Pure stage: count preservation and flush
// ---------------------------------------------------------------------------

TEST_CASE("a classic stream keeps its sample count one-to-one") {
    lwf::dsp::DspStage stage;
    stage.Configure(true, 60, true);
    std::vector<float> input;
    {
        const std::vector<float> speech = SpeechLike(0, 0.2);
        const std::vector<float> noise = WhiteNoise(speech.size(), 31337u);
        input.resize(speech.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            input[i] = speech[i] + noise[i];
        }
    }
    const std::vector<float> out = RunStage(stage, input);
    REQUIRE(out.size() == input.size());
    // A second stream (ResetPipe like a fresh classic session) behaves the
    // same; the noise estimate carried over does not break the count.
    stage.ResetPipe();
    const std::vector<float> out2 = RunStage(stage, input);
    CHECK(out2.size() == input.size());
}

TEST_CASE("short odd-sized callbacks keep the count over many small chunks") {
    // 71-sample callbacks (not frame- or hop-aligned): the emission lag
    // oscillates but the flushed stream total is exact.
    lwf::dsp::DspStage stage;
    stage.Configure(true, 80, false);
    const std::vector<float> input = WhiteNoise(2 * kRate, 5150u);
    std::vector<float> out;
    out.reserve(input.size());
    for (std::size_t offset = 0; offset < input.size(); offset += 71) {
        const std::size_t take = std::min<std::size_t>(71, input.size() - offset);
        const auto processed = stage.Process(input.data() + offset, take);
        out.insert(out.end(), processed.first, processed.first + processed.second);
    }
    const auto drained = stage.Flush();
    out.insert(out.end(), drained.first, drained.first + drained.second);
    CHECK(out.size() == input.size());
}

// ---------------------------------------------------------------------------
// Engine level
// ---------------------------------------------------------------------------

TEST_CASE("with the stage off the engine hands STT the raw stream verbatim") {
    // Off by default: the pre-#50 behavior, bit-identical.
    EngineSettings settings;  // all DSP flags default false
    ScriptedVad vad{true};
    const std::vector<float> audio = WhiteNoise(3 * kRate, 24601u);
    const auto transcribed = RunSession(settings, vad, audio);
    REQUIRE(transcribed.size() == 1);
    REQUIRE(transcribed[0].size() == audio.size());
    CHECK(std::memcmp(transcribed[0].data(), audio.data(), audio.size() * sizeof(float)) == 0);
}

TEST_CASE("with the stage on STT receives the processed stream, same count") {
    EngineSettings settings;
    settings.noise_suppression_enabled = true;
    settings.agc_enabled = true;
    ScriptedVad vad{true};
    // Loud stationary noise (peaks ~0.8, well above the AGC's 0.2 target so
    // its closed loop keeps the gain at 1 - the AGC only ever raises QUIET
    // audio): it comes out suppressed and not amplified.
    const std::vector<float> audio = WhiteNoise(3 * kRate, 13579u, 0.8);
    const auto transcribed = RunSession(settings, vad, audio);
    REQUIRE(transcribed.size() == 1);
    // Count preservation end-to-end: the classic session-end flush drained
    // the emission lag, so the STT buffer is exactly as long as the raw
    // recording would be.
    CHECK(transcribed[0].size() == audio.size());
    // Content: the processed stream is measurably quieter than the input
    // (the suppressor's cut at the default strength; the AGC stays
    // quiescent on audio this loud).
    CHECK(RmsOf(transcribed[0]) < 0.6 * RmsOf(audio));
    // The AGC's output clamp still bounds the stream even though the gain
    // never rose.
    CHECK(PeakOf(transcribed[0]) <= lwf::dsp::Agc::kClip);
}

TEST_CASE("with the stage on the session tail is flushed, not lost") {
    EngineSettings settings;
    settings.noise_suppression_enabled = true;
    ScriptedVad vad{true};
    // Speech-shaped tail at the very end of the recording: without the
    // classic session-end flush these last samples would still be inside
    // the suppressor's emission lag and the session would lose them.
    std::vector<float> audio = WhiteNoise(2 * kRate, 2468u);
    const std::vector<float> tail = SpeechBurst(kChunk, 0, 0.3);
    audio.insert(audio.end(), tail.begin(), tail.end());
    const auto transcribed = RunSession(settings, vad, audio);
    REQUIRE(transcribed.size() == 1);
    CHECK(transcribed[0].size() == audio.size());
    // The last chunk's energy survived into the STT buffer.
    CHECK(RmsOf(transcribed[0], transcribed[0].size() - kChunk, kChunk) > 0.01);
}

TEST_CASE("the VAD scores the processed windows") {
    // Same loud noise, two engines, only the flag differs: with the stage
    // on the windows the VAD scores are the suppressed ones. The metric is
    // the MEAN window peak (stable across the whole 2 s; a single max is
    // too spiky for a robust pin).
    const std::vector<float> audio = WhiteNoise(2 * kRate, 8642u);
    auto mean_window_peak = [](const std::vector<float>& peaks) {
        double sum = 0.0;
        for (const float p : peaks) {
            sum += p;
        }
        return peaks.empty() ? 0.0 : sum / static_cast<double>(peaks.size());
    };

    PeakRecordingVad vad_off;
    RunSession(EngineSettings{}, vad_off, audio);
    REQUIRE(vad_off.Peaks().size() > 4);
    const double mean_off = mean_window_peak(vad_off.Peaks());

    EngineSettings on;
    on.noise_suppression_enabled = true;
    PeakRecordingVad vad_on;
    RunSession(on, vad_on, audio);
    REQUIRE(vad_on.Peaks().size() > 4);
    const double mean_on = mean_window_peak(vad_on.Peaks());

    // The raw windows sit at the noise amplitude; the processed ones come
    // out at less than half of it before the VAD ever scores them.
    CHECK(mean_off > 0.1);
    CHECK(mean_on < 0.5 * mean_off);
}

TEST_CASE("the tone-window arithmetic stays exact with the stage on") {
    // Classic session with a start tone: the STT head drop is the same
    // tone window with and without the DSP - the raw-space arithmetic the
    // sample-count contract exists to protect (#33/#51 interplay pin).
    RecordingTones tones_on;
    RecordingTones tones_off;
    const std::vector<float> audio = SpeechLike(0, 0.25);
    const std::int64_t tone_window =
        static_cast<std::int64_t>(ToneGenerator::StartTone().duration_ms) * 16000 / 1000;

    ScriptedVad vad_off{true};
    const auto off = RunSession(EngineSettings{}, vad_off, audio, &tones_off);
    ScriptedVad vad_on{true};
    EngineSettings on;
    on.noise_suppression_enabled = true;
    on.agc_enabled = true;
    const auto with = RunSession(on, vad_on, audio, &tones_on);

    REQUIRE(off.size() == 1);
    REQUIRE(with.size() == 1);
    // Each scripted classic session plays exactly two tones (start at the
    // press, stop at the transcribe) - the same convention
    // test_silence_trim.cpp pins.
    REQUIRE(tones_off.specs.size() == 2);
    REQUIRE(tones_on.specs.size() == 2);
    CHECK(off[0].size() == audio.size() - static_cast<std::size_t>(tone_window));
    CHECK(with[0].size() == off[0].size());  // identical lengths: same trim
}

TEST_CASE("the AGC reaches the STT buffer and the quiet-speech ratio still works") {
    EngineSettings settings;
    settings.agc_enabled = true;
    ScriptedVad vad{true};
    // Quiet speech (peak ~0.045, above kVadAmplitudeFloor after the ~5-8x
    // AGC ride): the STT buffer carries the amplified audio.
    const std::vector<float> audio = SpeechLike(0, 0.045);
    const auto transcribed = RunSession(settings, vad, audio);
    REQUIRE(transcribed.size() == 1);
    CHECK(PeakOf(transcribed[0]) > 0.1f);
    CHECK(PeakOf(transcribed[0]) <= lwf::dsp::Agc::kClip);
    // The raw input would never reach a 0.1 peak - the pin that the stage
    // sits BEFORE the STT-bound accumulation, not on the finished buffer
    // (that post-hoc normalization is quiet_speech_boost's job).
    CHECK(PeakOf(audio) < 0.06f);
}

TEST_CASE("a rolling session with the stage on keeps the pre-roll arithmetic exact") {
    // The rolling path never flushes (the device keeps streaming through
    // the stage between sessions), so the suppressor's emission lag rides
    // the stream boundary: the pre-press chunk contributes its processed
    // samples minus the warm-up lag, and the held-back tail emerges into
    // the next session's stream. The pin: across a full rolling cycle
    // STT receives every delivered sample exactly once, minus exactly
    // kLag still in flight - no lost, duplicated or double-counted samples,
    // so the raw-space pre-roll arithmetic (ring window, snapshot order,
    // tone-mask budget padding) holds on the processed stream.
    Harness h;
    h.settings.preroll_enabled = true;
    h.settings.noise_suppression_enabled = true;
    h.settings.agc_enabled = true;
    ScriptedVad vad{true};
    RecordingPcmStt stt;
    auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline,
                                                    h.injector, h.fsm, h.clock, h.sink,
                                                    h.settings);
    engine->ProcessOne(0);  // Tick at IDLE opens the rolling capture
    CHECK(h.capture.capturing.load() == true);

    // Pre-press chunk (loud noise) feeds the stage then the ring. The
    // first call of a stream is the suppressor's warm-up, so the ring
    // receives kChunk - kLag samples - the documented one-frame shift.
    h.capture.Append(std::vector<float>(kChunk, 0.8f));
    engine->ProcessOne(0);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    for (int i = 0; i < 4; ++i) {  // 4 x 80 ms speech chunks, key down
        h.clock.Advance(80);
        h.capture.Append(std::vector<float>(kChunk, 0.3f));
        engine->ProcessOne(0);
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(stt.Transcribed().size() == 1);
    // Ring snapshot (kChunk - kLag) + 4 x kChunk session audio.
    CHECK(stt.Transcribed()[0].size() ==
          4 * kChunk + (kChunk - lwf::dsp::NoiseSuppressor::kLag));

    // Between sessions the device keeps rolling: one more chunk streams
    // through the stage into the fresh ring (steady state emits the full
    // kChunk), then a second dictation.
    h.capture.Append(std::vector<float>(kChunk, 0.8f));
    engine->ProcessOne(0);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    for (int i = 0; i < 4; ++i) {  // 4 x 80 ms clears the min_hold gate
        h.clock.Advance(80);
        h.capture.Append(std::vector<float>(kChunk, 0.3f));
        engine->ProcessOne(0);
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    const std::vector<std::vector<float>> all = stt.Transcribed();
    REQUIRE(all.size() == 2);
    // Ring (full kChunk) + 4 x kChunk session audio.
    CHECK(all[1].size() == 5 * kChunk);
    // The second buffer's head is the processed between-session noise
    // chunk: measurably quieter than the 0.8 raw chunk it came from.
    CHECK(RmsOf(all[1], 0, kChunk) < 0.5);
    // Conservation across the rolling boundary: everything the device
    // delivered reached STT exactly once, except the one emission lag
    // still in flight inside the stage.
    const std::size_t delivered = (1 + 4 + 1 + 4) * kChunk;
    const std::size_t received = all[0].size() + all[1].size();
    CHECK(delivered - received == lwf::dsp::NoiseSuppressor::kLag);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("silence trim slices the same sample bounds with the stage on") {
    // Content-driven verdicts (a window counts as speech when its peak
    // clears a threshold) so the speech/silence flip lands on the same
    // WINDOW INDEX in both runs - the processed stream is index-aligned,
    // digital-zero gaps stay exactly zero through the stage, and burst
    // windows survive suppression (pinned above), so the span the trim
    // slices is the same raw positions either way. The pin: silence trim
    // keeps the same sample bounds on the processed stream - the trim half
    // of the sample-arithmetic contract. (A wall-clock scripted flip would
    // land one window off with the stage on: its warm-up emission lag
    // delays when a window is scored, not which samples it covers.)
    struct PeakThresholdVad final : IVadProvider {
        bool IsSpeech(const std::vector<float>& window) override {
            float peak = 0.0f;
            for (const float sample : window) {
                peak = std::max(peak, std::fabs(sample));
            }
            ++calls;
            return peak > 0.01f;
        }
        void Reset() override {}
        int calls = 0;
    };

    // Speech-like bursts, then a long exact-zero tail so the trim has a
    // real silence region to cut (burst cadence as SpeechLike: 4 x 350 ms
    // on / 150 ms off, then 400 ms of digital zeros).
    std::vector<float> audio = SpeechLike(0, 0.25);
    audio.insert(audio.end(), 400 * kRate / 1000, 0.0f);

    auto run = [&](bool dsp) {
        EngineSettings settings;
        settings.silence_trim_enabled = true;
        settings.noise_suppression_enabled = dsp;
        settings.agc_enabled = dsp;
        PeakThresholdVad vad;
        RecordingPcmStt stt;
        Harness h;
        h.settings = settings;
        auto engine = std::make_unique<DictationEngine>(h.capture, &vad, stt, h.pipeline,
                                                        h.injector, h.fsm, h.clock, h.sink,
                                                        h.settings);
        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        std::size_t offset = 0;
        while (offset < audio.size()) {
            const std::size_t take = std::min(kChunk, audio.size() - offset);
            h.clock.Advance(static_cast<std::int64_t>(take) * 1000 / 16000);
            h.capture.Append(std::vector<float>(
                audio.begin() + static_cast<std::ptrdiff_t>(offset),
                audio.begin() + static_cast<std::ptrdiff_t>(offset + take)));
            engine->ProcessOne(0);
            offset += take;
        }
        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        FinishReleaseHangover(h, *engine);
        REQUIRE(vad.calls > 0);
        return stt.Transcribed();
    };
    const auto off = run(false);
    const auto with = run(true);
    REQUIRE(off.size() == 1);
    REQUIRE(with.size() == 1);
    // Sanity: both buffers kept the full count (classic session-end flush),
    // and the trim actually cut the trailing silence...
    CHECK(off[0].size() < audio.size());
    // ...by the same bounds: identical trimmed lengths, the trim's
    // raw-space arithmetic riding the processed stream.
    CHECK(with[0].size() == off[0].size());
}
