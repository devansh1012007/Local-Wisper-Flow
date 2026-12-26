#pragma once

// Issue #50: optional local noise suppression + automatic gain control (AGC),
// applied to the capture stream BEFORE VAD scoring and STT-bound accumulation.
//
// What this is: a self-contained, in-repo DSP stage - NO vendored model, NO
// third-party DSP library, NO network. The noise suppressor is the classic
// spectral-subtraction family: 512-sample frames (32 ms at the engine's 16 kHz
// capture rate), 256-sample hop (50% overlap), sqrt-Hann analysis+synthesis
// windows (their overlap-add sums to exactly 1 in steady state), a radix-2
// FFT written in this file, a per-bin running noise-floor estimate tracked
// with a gated MCRA-lite recursive averager (noise-dominated frames - power
// below 10x the running estimate - move it with an asymmetric EMA, fast
// down / slower up, that converges on a stationary floor's true mean power;
// anything 10x above the floor, i.e. speech or transients, only creeps it
// at 1% per frame), an overestimation factor
// and gain floor derived from the user's strength setting, and
// attack/release smoothing on the per-bin spectral gains so the suppression
// does not pump between syllables. The gate constants were calibrated on the
// deterministic synthetic corpora of tests/test_dsp.cpp and
// bench/lwf_dsp_bench.cpp (docs/BENCHMARKS.md records the grid's outcome).
// The AGC is a slow closed-loop peak follower: it only ever raises quiet
// audio (gain in [1, 8]) - including, honestly, residual noise below its
// target when suppression is off; that ratio-preserving behavior is pinned
// by the tests and documented in README.md - smooths its gain with
// asymmetric rise/fall constants (anti-pump), freezes its gain under a
// silence floor so digital silence stays silent, and clamps the output
// against clipping. There is no look-ahead anywhere.
//
// What this is NOT (deliberate non-goals, mirrored in README.md):
//  - RNNoise: its reference model needs a vendored .weights blob plus its
//    DSP harness; the repo's dependency rules forbid inventing vendor data
//    and a mid-feature vendor fetch is high-risk. This stage is the honest
//    in-repo subset; RNNoise-class suppression of NON-stationary noise
//    (keyboard clacks) is a documented follow-up, not a claim.
//  - WER measurement: the "done when" of issue #50 asks for a measured word
//    error rate improvement on noisy speech. No speech corpus exists in this
//    repo, so no WER number is claimed anywhere. bench/lwf_dsp_bench.cpp
//    measures what CAN be measured offline and deterministically: SNR
//    improvement on synthetic noisy speech-like signals, AGC gain behavior,
//    and per-call latency percentiles. WER on real speech stays a documented
//    follow-up.
//
// Threading contract (mirrors the capture device's): Process() runs ONLY on
// the audio callback thread. Configure()/ResetPipe()/Flush() run on the
// worker thread and only while no audio callback can run the stage (a
// stopped capture device) - the classic session boundaries in
// DictationEngine. The enable/strength knobs are atomics so a Configure that
// races a ROLLING capture's still-streaming callbacks stays data-race-free
// (the strength is read once per Process call). No locks exist anywhere in
// the per-call path.
//
// Allocation contract: every buffer is allocated at construction (and grown
// at most once per first-seen larger callback size); the steady-state
// per-call path performs no allocation. bench/lwf_dsp_bench.cpp pins the
// per-call cost, which would expose any hidden allocation as a latency spike.
//
// Latency: spectral processing is causal-but-buffered: each call's emission
// lags the input by kLag = frame - hop = 256 samples (16 ms at 16 kHz) once
// the first frame of a stream has filled; during that warm-up a call may
// emit fewer samples than it consumed. Content stays index-aligned (output
// sample i is the processed input sample i - never time-shifted), and a
// Flush() drains the held-back tail so a stream's total emission equals its
// total input. The AGC adds zero additional latency.
//
// Interplay with the engine's sample arithmetic (issue #51/#33): the stage
// preserves the sample COUNT one-to-one (never drops or duplicates samples
// across a flushed stream), so every raw-sample-space bookkeeping invariant
// - the tone-window budget, the VAD speech span, the streaming commit
// offsets, the hangover tail windows - keeps holding on the processed
// stream. DictationEngine's session-head/stop-tone masks carry a bounded
// padding for the emission lag (see its comments).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace lwf::dsp {

// ---------------------------------------------------------------------------
// NoiseSuppressor: overlap-add spectral subtraction.
// ---------------------------------------------------------------------------
class NoiseSuppressor {
public:
    // Frame geometry in samples (rate-independent; 32 ms / 16 ms at 16 kHz).
    // A power-of-two frame with a half frame hop (50% overlap) makes the
    // sqrt-Hann pair satisfy constant-overlap-add exactly.
    static constexpr std::size_t kFrame = 512;
    static constexpr std::size_t kHop = kFrame / 2;
    // Steady-state emission lag: output sample i becomes final only after
    // the frame covering it is analyzed, which needs frame - hop samples of
    // look-back. This is the constant the engine's tone-window padding uses
    // (DictationEngine::BeginCapture / ArmPreRollToneMask).
    static constexpr std::size_t kLag = kFrame - kHop;

    // Strength mapping (the schema row noise_suppression_strength, 0-100):
    //  - overestimation factor beta: 1.0 (none) .. 2.5 (strong), linear in
    //    strength. Overestimating the noise estimate is the classic trade
    //    between residual noise and speech distortion.
    //  - spectral gain floor: 0.25 (max ~12 dB suppression) .. 0.10 (max
    //    ~20 dB). The floor keeps bins from being annihilated, bounding
    //    musical-noise artifacts and speech damage.
    static float Beta(int strength);
    static float GainFloor(int strength);

    NoiseSuppressor();

    // Processes count input samples (appended to the internal stream) and
    // writes the samples that have become final into out; returns the
    // emitted count. Once the stream's first frame has filled this is
    // exactly count (the emission lag); during warm-up it can be less.
    // Never emits more than count. out must have room for count samples.
    std::size_t Process(const float* in, float* out, std::size_t count, float beta,
                        float gain_floor);

    // Drains the held-back tail: pads the internal stream with zeros through
    // the pending analysis frames and writes the owed samples into out (the
    // padding's own output beyond the real stream end is dropped). After
    // Flush the stream's total emission equals its total input, so the
    // session that just ended keeps every sample it consumed. out must have
    // room for at least FlushCapacity() samples. beta/gain_floor are the
    // session's strength mapping (the padded frames carry the last real
    // samples, so they get the same spectral gains).
    static constexpr std::size_t FlushCapacity() { return kFrame * 2; }
    std::size_t Flush(float* out, std::size_t capacity, float beta, float gain_floor);

    // Clears the streaming pipe (delay line, synthesis accumulator) so a
    // session that starts on a freshly-stopped device cannot leak the
    // previous stream's held-back tail into its head. The per-bin noise
    // estimate and gain-smoothing state are deliberately KEPT: stationary
    // noise (a fan) does not restart its learning every dictation.
    void ResetPipe();

    // ---- introspection for tests/bench (read while the audio thread is
    // quiet: after a Flush/ResetPipe, or between engine sessions) ----
    std::int64_t consumed() const { return consumed_; }
    std::int64_t emitted() const { return emitted_; }
    // The MCRA-lite tracker's current per-bin noise power estimate for the
    // k-th analysis bin (0 .. kFrame/2).
    float NoiseEstimate(std::size_t bin) const { return noise_[bin]; }

private:
    // In-place radix-2 FFT on re_/im_ (kFrame points). forward=false is the
    // inverse, including the 1/N normalization.
    void Fft(bool forward);
    // Analyzes the frame at in_buf_'s head (starting at the absolute
    // position next_frame_start_), applies the spectral gain, and overlap-
    // adds the synthesized frame into ola_buf_. update_tracker=false freezes
    // the noise estimate and gain smoothing (used for Flush's zero padding,
    // which is bookkeeping, not signal).
    void ProcessFrame(float beta, float gain_floor, bool update_tracker);
    // Emits up to limit final samples into out and drops them from the
    // accumulator. Returns the emitted count.
    std::size_t Emit(float* out, std::size_t limit);

    // ---- streaming state (audio thread only) ----
    // Unconsumed input tail: its front is the absolute stream position
    // next_frame_start_. Kept below one frame plus the current chunk.
    std::vector<float> in_buf_;
    // Synthesis accumulator: ola_buf_[0] is the absolute output position
    // ola_head_ (== emitted_); it holds the unemitted final samples plus
    // the newest frame's overlap tail - bounded by kFrame + kHop after
    // every call's emit/erase.
    std::vector<float> ola_buf_;
    std::int64_t consumed_ = 0;  // total input samples appended
    std::int64_t emitted_ = 0;    // total output samples emitted
    // Absolute stream position of the next analysis frame's start; every
    // position below it is final (all its covering frames are processed).
    std::int64_t next_frame_start_ = 0;

    // ---- spectral state (audio thread only; kept across ResetPipe) ----
    std::vector<float> window_;    // sqrt-Hann analysis/synthesis window
    std::vector<float> noise_;     // per-bin power estimate (kFrame/2 + 1)
    std::vector<float> gain_prev_; // per-bin smoothed spectral gain

    // ---- FFT scratch (audio thread only) ----
    std::vector<float> re_;
    std::vector<float> im_;
    std::vector<float> wcos_;          // cos(2*pi*k/N), k < N/2
    std::vector<float> wsin_;          // sin(2*pi*k/N), k < N/2
    std::vector<std::uint32_t> rev_;   // bit-reversal permutation
};

// ---------------------------------------------------------------------------
// Agc: slow closed-loop peak follower, zero delay, never attenuates.
// ---------------------------------------------------------------------------
class Agc {
public:
    // Output-peak envelope the AGC drives quiet audio toward.
    static constexpr float kTarget = 0.2f;
    // Hard gain ceiling ("bounded gain"): 8x = +18 dB above the input.
    static constexpr float kMaxGain = 8.0f;
    // Output clamp: protects the STT input (and the cloud WavEncoder's
    // [-1, 1] contract) against clipping when a loud burst follows
    // amplified quiet speech.
    static constexpr float kClip = 0.98f;
    // Envelope below which the gain freezes (digital silence and extreme
    // quiet stay untouched - silence stays silent, and the noise floor is
    // not chased to max gain).
    static constexpr float kSilenceFloor = 0.003f;

    // Applies the gain in place; per-sample cost is a handful of
    // multiply-adds. gain()/envelope() expose the tracked state for tests
    // and the benchmark.
    void Process(float* samples, std::size_t count);

    // Clears the envelope/gain followers (gain back to 1.0). Called at the
    // same safe points as NoiseSuppressor::ResetPipe.
    void Reset();

    float gain() const { return gain_; }
    float envelope() const { return envelope_; }

private:
    // Tracked output-peak envelope (instant attack, ~250 ms release) and
    // the smoothed applied gain (~300 ms rise, ~1.5 s fall at 16 kHz; the
    // coefficients are per-sample and rate-independent in shape).
    float envelope_ = 0.0f;
    float gain_ = 1.0f;
};

// ---------------------------------------------------------------------------
// DspStage: the single facade the engine calls - suppressor, then AGC.
// ---------------------------------------------------------------------------
class DspStage {
public:
    // Steady-state emission lag of the whole stage (the AGC adds none).
    static constexpr std::size_t kLagSamples = NoiseSuppressor::kLag;

    DspStage();

    // Applies the per-session configuration (clamps strength internally).
    // Only call while no audio callback can run Process (a stopped device),
    // except the flags/strength are atomics so the rolling-session call
    // site in DictationEngine::BeginCapture stays data-race-free.
    void Configure(bool noise_suppression, int strength, bool agc);

    bool Active() const {
        return ns_on_.load(std::memory_order_relaxed) ||
               agc_on_.load(std::memory_order_relaxed);
    }

    // Audio-thread entry point: processes count samples and returns
    // {pointer-to-processed-buffer, emitted-count}. The pointer is into an
    // internal scratch buffer that stays valid until the next Process/
    // Flush call. When neither stage is enabled the input pointer/count is
    // returned unchanged (no copy). The emitted count is at most count and
    // equals count once the suppressor's first frame has filled (see
    // NoiseSuppressor::Process).
    std::pair<const float*, std::size_t> Process(const float* in, std::size_t count);

    // Worker-thread drain at classic session end (device stopped): emits
    // the held-back tail through both stages; the returned pair has the
    // same validity contract as Process's return.
    std::pair<const float*, std::size_t> Flush();

    // Worker-thread pipe reset at classic session start / engine teardown
    // (device stopped): the suppressor's noise estimate survives (issue
    // #50: a fan does not restart its learning per dictation).
    void ResetPipe();

private:
    std::atomic<bool> ns_on_{false};
    std::atomic<bool> agc_on_{false};
    std::atomic<int> strength_{60};

    NoiseSuppressor ns_;
    Agc agc_;
    std::vector<float> out_;    // per-Process output scratch
    std::vector<float> flush_;  // per-Flush output scratch
};

}  // namespace lwf::dsp
