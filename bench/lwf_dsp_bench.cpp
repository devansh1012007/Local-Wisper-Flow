// Issue #50: offline benchmark for the local DSP stage (noise suppression +
// AGC) - the "benchmarked before enabling" evidence the issue asks for.
//
// Everything here is deterministic synthetic signal work (LCG noise, LCG
// phase ensembles, exact sines): no recordings, no network, no model files.
// Run it:
//
//   ./build/lwf-dsp-bench [seconds]
//
// What it measures (and what it deliberately does not):
//  - Suppression: SNR delta on synthetic noisy speech-like signals (sine
//    bursts + band noise + white floor) at three input SNRs and three
//    strength settings, where SNR = burst-region RMS / gap-region RMS of
//    the same signal (the segmental proxy; the reference speech is known by
//    construction so no transcription is involved).
//  - AGC: input peak -> output peak and the settled gain for four input
//    levels (quiet to loud).
//  - Latency: per-Process-call wall time in microseconds (p50/p95/p99/max)
//    for 512- and 480-sample callbacks plus one session-end Flush - the
//    number that says the stage is safe to run on the audio callback.
//  - The stage's emission lag (the algorithmic latency of the spectral
//    stage) and a determinism check (same input -> identical output).
//
// HONEST LIMITATION (issue #50's "done when"): a measured WORD ERROR RATE
// improvement on noisy speech needs a labeled speech corpus + a live STT
// engine, neither of which this repo vendors or runs in CI. No WER number is
// claimed or printed anywhere. The signal-level SNR deltas below say the
// suppression does its spectral job; whether that translates to fewer
// transcription errors must be measured on real speech as a follow-up (see
// README.md / docs/BENCHMARKS.md).

#include "audio/Dsp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kRate = 16000;
constexpr double kPi = 3.14159265358979323846;

using Clock = std::chrono::steady_clock;

double Percentile(std::vector<double>& samples, double fraction) {
    if (samples.empty()) {
        return 0.0;
    }
    std::sort(samples.begin(), samples.end());
    const std::size_t index = static_cast<std::size_t>(fraction *
                                                       static_cast<double>(samples.size() - 1));
    return samples[index];
}

float LcgNoise(std::uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<double>(state >> 8) / 8388608.0 - 1.0);
}

// Speech-like reference: amplitude-modulated three-tone cluster, 350 ms on /
// 150 ms off (word-like cadence; energy spread over the spectrum so it is
// nothing like a flat noise floor).
std::vector<float> SpeechReference(std::size_t samples) {
    std::vector<float> pcm(samples, 0.0f);
    const std::size_t word = 350 * kRate / 1000;
    const std::size_t gap = 150 * kRate / 1000;
    std::size_t pos = 0;
    while (pos + word < samples) {
        for (std::size_t i = 0; i < word; ++i) {
            const double t = static_cast<double>(pos + i) / static_cast<double>(kRate);
            const double envelope = 0.6 + 0.4 * std::sin(2.0 * kPi * 4.0 * t);
            const double tone = std::sin(2.0 * kPi * 220.0 * t) +
                                0.5 * std::sin(2.0 * kPi * 440.0 * t) +
                                0.25 * std::sin(2.0 * kPi * 660.0 * t);
            pcm[pos + i] = static_cast<float>(envelope * tone / 1.75);
        }
        pos += word + gap;
    }
    return pcm;
}

// Band-shaped noise (fan/keyboard-ish): white noise through a one-pole
// lowpass (~800 Hz) then a one-pole highpass (~250 Hz). Deterministic LCG.
std::vector<float> BandNoise(std::size_t samples, std::uint32_t seed) {
    std::vector<float> pcm(samples);
    std::uint32_t state = seed;
    double lp = 0.0;      // lowpass state
    double hp_y = 0.0;    // highpass output state
    double hp_x_prev = 0.0;
    constexpr double kLpAlpha = 0.16;   // ~800 Hz one-pole at 16 kHz
    constexpr double kHpAlpha = 0.05;  // ~250 Hz one-pole at 16 kHz
    for (std::size_t i = 0; i < samples; ++i) {
        const double x = LcgNoise(state);
        lp += kLpAlpha * (x - lp);
        hp_y = kHpAlpha * (hp_y + lp - hp_x_prev);
        hp_x_prev = lp;
        pcm[i] = static_cast<float>(hp_y);
    }
    return pcm;
}

std::vector<float> WhiteNoise(std::size_t samples, std::uint32_t seed) {
    std::vector<float> pcm(samples);
    std::uint32_t state = seed;
    for (std::size_t i = 0; i < samples; ++i) {
        pcm[i] = LcgNoise(state);
    }
    return pcm;
}

double RmsRegion(const std::vector<float>& pcm, const std::vector<bool>& mask,
                 bool speech_region) {
    double sum = 0.0;
    std::size_t count = 0;
    for (std::size_t i = 0; i < pcm.size(); ++i) {
        if (mask[i] == speech_region) {
            sum += static_cast<double>(pcm[i]) * static_cast<double>(pcm[i]);
            ++count;
        }
    }
    return count == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(count));
}

// The speech-region mask (true inside a 350 ms burst) - derived from the
// same cadence SpeechReference used, skipping the first frame (the stage's
// boundary ramp-in).
std::vector<bool> SpeechMask(std::size_t samples) {
    std::vector<bool> mask(samples, false);
    const std::size_t word = 350 * kRate / 1000;
    const std::size_t gap = 150 * kRate / 1000;
    std::size_t pos = lwf::dsp::NoiseSuppressor::kFrame;  // skip warm-up edge
    while (pos + word < samples) {
        for (std::size_t i = 0; i < word; ++i) {
            mask[pos + i] = true;
        }
        pos += word + gap;
    }
    return mask;
}

// Runs `signal` through the stage in chunk-sized callbacks and flushes at
// the end (the classic-session shape).
std::vector<float> RunThrough(lwf::dsp::DspStage& stage, const std::vector<float>& signal,
                              std::size_t chunk) {
    std::vector<float> out;
    out.reserve(signal.size());
    for (std::size_t offset = 0; offset < signal.size(); offset += chunk) {
        const std::size_t take = std::min(chunk, signal.size() - offset);
        const auto processed = stage.Process(signal.data() + offset, take);
        out.insert(out.end(), processed.first, processed.first + processed.second);
    }
    const auto drained = stage.Flush();
    out.insert(out.end(), drained.first, drained.first + drained.second);
    return out;
}

struct SnrResult {
    double snr_in_db;
    double snr_out_db;
    double noise_reduction_db;
    double speech_retention_db;
};

// SNR = burst RMS / gap RMS, on the same signal before and after; the noise
// reduction and speech retention columns are the two halves of that delta.
SnrResult Measure(const std::vector<float>& noisy, const std::vector<float>& processed,
                  const std::vector<bool>& mask) {
    const double speech_in = RmsRegion(noisy, mask, true);
    const double noise_in = RmsRegion(noisy, mask, false);
    const double speech_out = RmsRegion(processed, mask, true);
    const double noise_out = RmsRegion(processed, mask, false);
    SnrResult r{};
    r.snr_in_db = 20.0 * std::log10(speech_in / std::max(noise_in, 1e-9));
    r.snr_out_db = 20.0 * std::log10(speech_out / std::max(noise_out, 1e-9));
    r.noise_reduction_db = 20.0 * std::log10(noise_in / std::max(noise_out, 1e-9));
    r.speech_retention_db = 20.0 * std::log10(speech_out / std::max(speech_in, 1e-9));
    return r;
}

}  // namespace

int main(int argc, char** argv) {
    const double seconds = argc > 1 ? std::atof(argv[1]) : 8.0;
    const std::size_t total = static_cast<std::size_t>(seconds * kRate);

    std::printf("lwf-dsp-bench seconds=%.1f rate=%zu frame=%zu hop=%zu lag=%zu samples\n",
                seconds, kRate, lwf::dsp::NoiseSuppressor::kFrame,
                lwf::dsp::NoiseSuppressor::kHop, lwf::dsp::NoiseSuppressor::kLag);
    std::printf("strength map: beta %.2f..%.2f gain floor %.3f..%.3f\n",
                lwf::dsp::NoiseSuppressor::Beta(0), lwf::dsp::NoiseSuppressor::Beta(100),
                lwf::dsp::NoiseSuppressor::GainFloor(0),
                lwf::dsp::NoiseSuppressor::GainFloor(100));

    // ------------------------------------------------------------------
    // 1. Suppression: SNR delta per input SNR x strength.
    // ------------------------------------------------------------------
    const std::vector<float> speech = SpeechReference(total);
    const std::vector<bool> mask = SpeechMask(total);
    const std::vector<float> band = BandNoise(total, 4242u);
    const std::vector<float> white = WhiteNoise(total, 1717u);

    std::printf("\n-- suppression: SNR delta (dB) on speech+noise --------------\n");
    std::printf("input SNR  strength   SNR in  SNR out  delta  noise-  speech-\n");
    std::printf("     (dB)        (0-100)     (dB)     (dB)   (dB)    cut dB  keep dB\n");
    for (const double target_snr_db : {0.0, 5.0, 10.0}) {
        // Scale the noise ensemble so the gap regions sit `target_snr_db`
        // below the burst regions of the reference.
        const double speech_rms = RmsRegion(speech, mask, true);
        const double noise_rms =
            std::sqrt((RmsRegion(band, mask, false) * RmsRegion(band, mask, false) +
                       RmsRegion(white, mask, false) * RmsRegion(white, mask, false)) /
                      2.0);
        const double wanted =
            speech_rms / std::pow(10.0, target_snr_db / 20.0) / std::max(noise_rms, 1e-9);
        std::vector<float> noisy(total);
        for (std::size_t i = 0; i < total; ++i) {
            noisy[i] = speech[i] + static_cast<float>(
                                       wanted * 0.7 * band[i] + wanted * 0.7 * white[i]);
        }
        for (const int strength : {25, 60, 100}) {
            lwf::dsp::DspStage stage;
            stage.Configure(true, strength, false);
            const std::vector<float> out = RunThrough(stage, noisy, 512);
            const SnrResult m = Measure(noisy, out, mask);
            std::printf("%9.1f  %9d  %7.2f  %7.2f  %6.2f  %6.2f  %6.2f\n",
                        target_snr_db, strength, m.snr_in_db, m.snr_out_db,
                        m.snr_out_db - m.snr_in_db, m.noise_reduction_db,
                        m.speech_retention_db);
        }
    }

    // ------------------------------------------------------------------
    // 2. AGC: input level -> output level + the actually-settled gain.
    // ------------------------------------------------------------------
    // Drives the bare Agc (the DspStage facade applies it after the
    // suppressor; in isolation the numbers are the same closed loop
    // without the suppressor's residual noise riding the envelope). The
    // gain column is the follower's FINAL internal gain - what the
    // anti-pump smoothing settled at - not an output/input ratio (which
    // the clip clamp would smear on loud rows).
    std::printf("\n-- AGC: level ride (target peak %.2f, max gain %.1fx) -------\n",
                lwf::dsp::Agc::kTarget, lwf::dsp::Agc::kMaxGain);
    std::printf("input peak  output peak  settled gain\n");
    for (const double amplitude : {0.02, 0.05, 0.2, 0.8}) {
        std::vector<float> pcm(total);
        for (std::size_t i = 0; i < total; ++i) {
            pcm[i] = static_cast<float>(amplitude) * speech[i];
        }
        lwf::dsp::Agc agc;
        for (std::size_t offset = 0; offset < pcm.size(); offset += 512) {
            const std::size_t take = std::min<std::size_t>(512, pcm.size() - offset);
            agc.Process(pcm.data() + offset, take);
        }
        float out_peak = 0.0f;
        for (const float sample : pcm) {
            out_peak = std::max(out_peak, std::fabs(sample));
        }
        std::printf("%10.2f  %12.3f  %13.3f\n", amplitude, out_peak,
                    static_cast<double>(agc.gain()));
    }

    // ------------------------------------------------------------------
    // 3. Latency: per-Process-call microseconds (the audio-callback cost).
    // ------------------------------------------------------------------
    const std::size_t bench_seconds = 60;
    const std::size_t latency_samples = bench_seconds * kRate;
    std::vector<float> signal(latency_samples);
    {
        const std::vector<float> s = SpeechReference(latency_samples);
        const std::vector<float> w = WhiteNoise(latency_samples, 90210u);
        for (std::size_t i = 0; i < latency_samples; ++i) {
            signal[i] = s[i] + 0.05f * w[i];
        }
    }
    std::printf("\n-- latency: per-call wall time, %zu s of audio -------------\n",
                bench_seconds);
    for (const std::size_t chunk : {std::size_t{512}, std::size_t{480}}) {
        lwf::dsp::DspStage stage;
        stage.Configure(true, 60, true);
        std::vector<double> micros;
        micros.reserve(latency_samples / chunk + 1);
        for (std::size_t offset = 0; offset < latency_samples; offset += chunk) {
            const std::size_t take = std::min(chunk, latency_samples - offset);
            const auto t0 = Clock::now();
            const auto processed = stage.Process(signal.data() + offset, take);
            const auto t1 = Clock::now();
            micros.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
            (void)processed;
        }
        // The session-end flush (one call per dictation).
        const auto f0 = Clock::now();
        const auto drained = stage.Flush();
        const auto f1 = Clock::now();
        const double flush_us = std::chrono::duration<double, std::micro>(f1 - f0).count();
        (void)drained;
        std::printf("chunk %3zu: p50 %7.1f us  p95 %7.1f us  p99 %7.1f us  max %7.1f us"
                    "  flush %7.1f us\n",
                    chunk, Percentile(micros, 0.50), Percentile(micros, 0.95),
                    Percentile(micros, 0.99), Percentile(micros, 1.0), flush_us);
        // A 512-sample callback is 32 ms of audio: print the budget fraction.
        if (chunk == 512) {
            const double budget_us =
                static_cast<double>(chunk) * 1e6 / static_cast<double>(kRate);
            std::printf("            p99 is %.4f%% of the %.0f ms callback budget\n",
                        100.0 * Percentile(micros, 0.99) / budget_us,
                        budget_us / 1000.0);
        }
    }

    // ------------------------------------------------------------------
    // 4. Determinism + emission lag sanity.
    // ------------------------------------------------------------------
    const std::vector<float> probe = SpeechReference(4 * kRate);
    lwf::dsp::DspStage a;
    a.Configure(true, 60, true);
    const std::vector<float> first = RunThrough(a, probe, 512);
    lwf::dsp::DspStage b;
    b.Configure(true, 60, true);
    const std::vector<float> second = RunThrough(b, probe, 512);
    const bool identical =
        first.size() == second.size() &&
        std::memcmp(first.data(), second.data(), first.size() * sizeof(float)) == 0;
    std::printf("\ndeterminism: %s\n", identical ? "identical (byte-for-byte)" : "MISMATCH");
    std::printf("count contract: input %zu -> output %zu samples (flush drains the"
                " %zu-sample emission lag)\n",
                probe.size(), first.size(), lwf::dsp::NoiseSuppressor::kLag);

    std::printf("\nWER caveat: no word-error-rate number is claimed - that needs a\n"
                "labeled speech corpus and a live STT run (see docs/BENCHMARKS.md).\n");
    return 0;
}
