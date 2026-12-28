#include "audio/Dsp.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lwf::dsp {
namespace {

constexpr double kTwoPi = 6.283185307179586476925286766559;

// Power floor so a fully-silent bin divides by a non-zero value in the
// gain formula (keeps NaN out of the spectral path on digital silence).
constexpr float kPowerEpsilon = 1e-12f;

}  // namespace

// ---------------------------------------------------------------------------
// NoiseSuppressor - strength mapping, construction
// ---------------------------------------------------------------------------

float NoiseSuppressor::Beta(int strength) {
    const int clamped = strength < 0 ? 0 : (strength > 100 ? 100 : strength);
    return 1.0f + 1.5f * static_cast<float>(clamped) / 100.0f;
}

float NoiseSuppressor::GainFloor(int strength) {
    const int clamped = strength < 0 ? 0 : (strength > 100 ? 100 : strength);
    return 0.25f - 0.15f * static_cast<float>(clamped) / 100.0f;
}

NoiseSuppressor::NoiseSuppressor() {
    // sqrt-Hann window: analysis AND synthesis use the same window, whose
    // squares overlap-add to exactly the Hann window - which itself sums to
    // a constant 1 at 50% overlap. That is the constant-overlap-add
    // property the identity path relies on (gain = 1 everywhere must
    // reconstruct the input, up to the stream's boundary frames).
    window_.resize(kFrame);
    for (std::size_t n = 0; n < kFrame; ++n) {
        const double hann = 0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(n) /
                                                 static_cast<double>(kFrame)));
        window_[n] = static_cast<float>(std::sqrt(hann));
    }
    noise_.assign(kFrame / 2 + 1, 0.0f);
    gain_prev_.assign(kFrame / 2 + 1, 1.0f);

    // FFT tables for N = kFrame (a power of two by the constants above).
    re_.assign(kFrame, 0.0f);
    im_.assign(kFrame, 0.0f);
    const std::size_t half = kFrame / 2;
    wcos_.resize(half);
    wsin_.resize(half);
    for (std::size_t k = 0; k < half; ++k) {
        wcos_[k] = static_cast<float>(std::cos(kTwoPi * static_cast<double>(k) /
                                               static_cast<double>(kFrame)));
        wsin_[k] = static_cast<float>(std::sin(kTwoPi * static_cast<double>(k) /
                                               static_cast<double>(kFrame)));
    }
    rev_.resize(kFrame);
    const std::size_t levels = static_cast<std::size_t>(
        std::llround(std::log2(static_cast<double>(kFrame))));
    for (std::size_t i = 0; i < kFrame; ++i) {
        std::uint32_t r = 0;
        for (std::size_t b = 0; b < levels; ++b) {
            if ((i & (std::size_t{1} << b)) != 0) {
                r |= std::uint32_t{1} << (levels - 1 - b);
            }
        }
        rev_[i] = r;
    }

    // Preallocated streaming buffers: one frame of input residue plus a
    // 2048-sample headroom covers every callback size the capture plausibly
    // delivers at 16 kHz; a first-seen larger chunk grows them exactly
    // once (see Process), never in steady state.
    in_buf_.reserve(kFrame + 2048);
    ola_buf_.reserve(kFrame + kHop + 2048);
}

// ---------------------------------------------------------------------------
// NoiseSuppressor - streaming
// ---------------------------------------------------------------------------

std::size_t NoiseSuppressor::Process(const float* in, float* out, std::size_t count,
                                     float beta, float gain_floor) {
    if (count == 0) {
        return 0;
    }
    if (in_buf_.size() + count > in_buf_.capacity()) {
        // First-seen larger callback: grow the preallocated buffers once.
        in_buf_.reserve(in_buf_.size() + count);
    }
    in_buf_.insert(in_buf_.end(), in, in + count);
    consumed_ += static_cast<std::int64_t>(count);

    // Consume every complete analysis frame. Each frame's front sits at
    // next_frame_start_ (in_buf_'s front); consuming kHop per frame keeps
    // the invariant while the loop runs.
    while (in_buf_.size() >= kFrame) {
        ProcessFrame(beta, gain_floor, true);
        in_buf_.erase(in_buf_.begin(), in_buf_.begin() + static_cast<std::ptrdiff_t>(kHop));
    }

    // Emit what this call owes: min(count, final-available). Once the first
    // frame of the stream has filled, the available final region grows by
    // exactly count per call, so steady state emits exactly count and the
    // emission lag holds at kLag.
    return Emit(out, count);
}

std::size_t NoiseSuppressor::Flush(float* out, std::size_t capacity, float beta,
                                    float gain_floor) {
    // Drain: push zero padding through analysis frames until every REAL
    // input sample has become final (next_frame_start_ >= the real stream
    // end), then emit exactly the owed tail. The padding's synthesized
    // output beyond the real end stays in the accumulator and is dropped -
    // the stream's total emission equals its total input afterwards.
    const std::int64_t real_end = consumed_;
    while (next_frame_start_ < real_end) {
        const std::size_t pad = kFrame - in_buf_.size();
        in_buf_.insert(in_buf_.end(), pad, 0.0f);
        // update_tracker=false: the zero padding is bookkeeping, not
        // signal - letting it update the noise tracker would dive the
        // estimate toward zero at every session end (a fan would re-learn
        // after every dictation, which ResetPipe's keep-the-estimator rule
        // exists to prevent).
        ProcessFrame(beta, gain_floor, false);
        in_buf_.erase(in_buf_.begin(), in_buf_.begin() + static_cast<std::ptrdiff_t>(kHop));
    }
    // Owed tail: the real-input samples still unemitted. With 512-sample
    // callbacks this is exactly kLag; odd callback sizes keep it under
    // kFrame + kHop (see Process), so FlushCapacity() = 2 frames covers it.
    const std::int64_t owed = real_end - emitted_;
    if (owed <= 0) {
        return 0;
    }
    return Emit(out, static_cast<std::size_t>(std::min<std::int64_t>(
                         owed, static_cast<std::int64_t>(capacity))));
}

void NoiseSuppressor::ResetPipe() {
    // Keep noise_ and gain_prev_ (the learning state); drop the streaming
    // geometry back to a fresh stream.
    in_buf_.clear();
    ola_buf_.clear();
    consumed_ = 0;
    emitted_ = 0;
    next_frame_start_ = 0;
}

// ---------------------------------------------------------------------------
// NoiseSuppressor - one analysis frame
// ---------------------------------------------------------------------------

void NoiseSuppressor::ProcessFrame(float beta, float gain_floor, bool update_tracker) {
    // Analysis: sqrt-Hann window into the FFT scratch (real input).
    for (std::size_t n = 0; n < kFrame; ++n) {
        re_[n] = in_buf_[n] * window_[n];
        im_[n] = 0.0f;
    }
    Fft(true);

    // Spectral subtraction over the unique bins [0, kFrame/2]; the mirrored
    // bins get the same real gain so the spectrum stays conjugate-symmetric
    // and the inverse transform returns a real signal.
    const std::size_t half = kFrame / 2;
    for (std::size_t k = 0; k <= half; ++k) {
        const float power = re_[k] * re_[k] + im_[k] * im_[k];

        // MCRA-lite noise tracker, gated (constants calibrated on the
        // deterministic synthetic corpora of tests/test_dsp.cpp +
        // bench/lwf_dsp_bench.cpp; docs/BENCHMARKS.md records the measured
        // outcome): a per-frame speech-presence gate decides whether this
        // bin's observed power is noise-dominated - power < 10 x the
        // running estimate. Noise-dominated frames move the estimate with
        // an asymmetric EMA: fast toward lower power (0.4 - the classic
        // dive that keeps speech-envelope dips and inter-word silence
        // pulling the estimate down to the floor) and slower toward higher
        // power (0.2 - converging on a stationary floor within ~0.5 s; the
        // un-gated asymmetric filter this design replaced settled near the
        // floor's lower envelope, underestimating stationary noise ~6x
        // and leaving ~4 dB of suppression on the table). A gated-out
        // frame (speech, a door slam - anything 10x above the floor) only
        // creeps the estimate at 1% per frame, so a 350 ms burst
        // inflates it by at most ~20% while it passes, and the inter-burst
        // silence dives it right back. Digital silence takes the fast-down
        // path to zero, which is what keeps clean speech between bursts
        // unsubtracted. Frozen during Flush padding.
        if (update_tracker) {
            if (power < 10.0f * noise_[k]) {
                if (power < noise_[k]) {
                    noise_[k] = 0.6f * noise_[k] + 0.4f * power;
                } else {
                    noise_[k] = 0.8f * noise_[k] + 0.2f * power;
                }
            } else {
                noise_[k] = 0.99f * noise_[k] + 0.01f * power;
            }
        }

        // Spectral gain: subtract the overestimated noise floor, floored so
        // suppression is bounded (musical-noise + speech-damage bound).
        float gain;
        if (power <= kPowerEpsilon) {
            gain = 1.0f;  // fully-silent bin: nothing to subtract
        } else {
            gain = 1.0f - beta * noise_[k] / power;
        }
        if (gain < gain_floor) {
            gain = gain_floor;
        } else if (gain > 1.0f) {
            gain = 1.0f;
        }

        // Attack/release smoothing on the spectral gain: rising gain (a
        // speech onset arriving, suppression loosening) reacts in ~2
        // frames; falling gain (speech leaving, suppression deepening)
        // takes ~10 frames, which protects speech onsets from being
        // chopped while still re-suppressing a returned noise floor within
        // a syllable gap. Frozen during Flush padding.
        if (update_tracker) {
            const float prev = gain_prev_[k];
            gain = gain > prev ? 0.5f * prev + 0.5f * gain : 0.9f * prev + 0.1f * gain;
            gain_prev_[k] = gain;
        }

        // Apply the gain to the bin and its mirror.
        re_[k] *= gain;
        im_[k] *= gain;
        if (k != 0 && k != half) {
            const std::size_t mirror = kFrame - k;
            re_[mirror] *= gain;
            im_[mirror] *= gain;
        }
    }

    // Inverse FFT; re_ holds the filtered windowed frame (im_ is zero up to
    // float dust - the symmetric real gain preserves conjugate symmetry).
    Fft(false);

    // Synthesis: multiply by the same sqrt-Hann and overlap-add into
    // ola_buf_ at the frame's absolute position. The frame covers
    // [next_frame_start_, next_frame_start_ + kFrame); positions below
    // next_frame_start_ are already final and never touched.
    const std::size_t offset = static_cast<std::size_t>(next_frame_start_ - emitted_);
    if (ola_buf_.size() < offset + kFrame) {
        // Bounded growth: the accumulator only ever holds the unemitted
        // final region plus the newest frame's tail (<= kFrame + kHop after
        // each call's emit/erase); steady state never reallocates.
        ola_buf_.resize(offset + kFrame, 0.0f);
    }
    for (std::size_t n = 0; n < kFrame; ++n) {
        ola_buf_[offset + n] += re_[n] * window_[n];
    }
    next_frame_start_ += static_cast<std::int64_t>(kHop);
}

std::size_t NoiseSuppressor::Emit(float* out, std::size_t limit) {
    // Final samples are those at absolute positions in [emitted_,
    // next_frame_start_): every frame covering them has been processed.
    const std::int64_t available = next_frame_start_ - emitted_;
    if (available <= 0 || limit == 0) {
        return 0;
    }
    const std::int64_t take = std::min<std::int64_t>(available,
                                                     static_cast<std::int64_t>(limit));
    std::memcpy(out, ola_buf_.data(), static_cast<std::size_t>(take) * sizeof(float));
    emitted_ += take;
    // Drop the emitted prefix from the accumulator; what remains is the
    // still-unemitted final region plus the newest frame's overlap tail.
    const std::size_t drop = static_cast<std::size_t>(take);
    if (drop >= ola_buf_.size()) {
        ola_buf_.clear();
    } else {
        ola_buf_.erase(ola_buf_.begin(), ola_buf_.begin() + static_cast<std::ptrdiff_t>(drop));
    }
    return static_cast<std::size_t>(take);
}

// ---------------------------------------------------------------------------
// NoiseSuppressor - radix-2 FFT
// ---------------------------------------------------------------------------

void NoiseSuppressor::Fft(bool forward) {
    // Iterative in-place Cooley-Tukey. Sign convention: forward computes
    // X[k] = sum_n x[n] * e^{-2*pi*i*k*n/N} (twiddle w = e^{-2*pi*i*t/N} =
    // wcos_[t] - i*wsin_[t]); the inverse uses the conjugate twiddle and
    // divides by N.
    const std::size_t n = kFrame;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t j = rev_[i];
        if (j > i) {
            std::swap(re_[i], re_[j]);
            std::swap(im_[i], im_[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const std::size_t half_len = len / 2;
        const std::size_t step = n / len;
        for (std::size_t base = 0; base < n; base += len) {
            for (std::size_t j = 0; j < half_len; ++j) {
                const std::size_t t = j * step;
                const float wr = wcos_[t];
                const float wi = forward ? -wsin_[t] : wsin_[t];
                const std::size_t a = base + j;
                const std::size_t b = a + half_len;
                const float xr = re_[b] * wr - im_[b] * wi;
                const float xi = re_[b] * wi + im_[b] * wr;
                re_[b] = re_[a] - xr;
                im_[b] = im_[a] - xi;
                re_[a] += xr;
                im_[a] += xi;
            }
        }
    }
    if (!forward) {
        const float inv = 1.0f / static_cast<float>(n);
        for (std::size_t i = 0; i < n; ++i) {
            re_[i] *= inv;
            im_[i] *= inv;
        }
    }
}

// ---------------------------------------------------------------------------
// Agc
// ---------------------------------------------------------------------------

void Agc::Process(float* samples, std::size_t count) {
    // Closed loop on the OUTPUT peak: the envelope tracks what the
    // downstream stages (VAD, STT) actually hear. Instant attack (no
    // look-ahead, by design), ~250 ms release at 16 kHz (per-sample decay
    // 0.99975); the gain moves toward its desired value with ~300 ms rise
    // / ~1.5 s fall time constants. Everything is clamped so the stage can
    // never blow up: gain in [1, kMaxGain], output in [-kClip, kClip].
    constexpr float kEnvelopeDecay = 0.99975f;
    constexpr float kGainRiseCoef = 1.0f / 4800.0f;
    constexpr float kGainFallCoef = 1.0f / 24000.0f;
    for (std::size_t i = 0; i < count; ++i) {
        float y = samples[i] * gain_;
        if (y > kClip) {
            y = kClip;
        } else if (y < -kClip) {
            y = -kClip;
        }
        samples[i] = y;

        const float abs_y = std::fabs(y);
        envelope_ = abs_y > envelope_ ? abs_y : envelope_ * kEnvelopeDecay;

        // Desired gain: raise quiet audio toward the target envelope, never
        // attenuate. Under the silence floor the gain holds (chasing pure
        // silence would pin the gain at max and amplify the noise floor).
        float desired = 1.0f;
        if (envelope_ < kTarget) {
            if (envelope_ >= kSilenceFloor) {
                desired = kTarget / envelope_;
                if (desired > kMaxGain) {
                    desired = kMaxGain;
                }
            } else {
                desired = gain_;
            }
        }
        // Anti-pump smoothing: rising gain (quiet audio being brought up)
        // moves ~16x faster than falling gain (a loud burst reining it in),
        // so neither direction can oscillate at an audible rate.
        const float coef = desired > gain_ ? kGainRiseCoef : kGainFallCoef;
        gain_ += (desired - gain_) * coef;
    }
}

void Agc::Reset() {
    envelope_ = 0.0f;
    gain_ = 1.0f;
}

// ---------------------------------------------------------------------------
// DspStage
// ---------------------------------------------------------------------------

DspStage::DspStage() {
    out_.resize(NoiseSuppressor::kFrame + 2048);
    flush_.resize(NoiseSuppressor::FlushCapacity());
}

void DspStage::Configure(bool noise_suppression, int strength, bool agc) {
    ns_on_.store(noise_suppression, std::memory_order_relaxed);
    agc_on_.store(agc, std::memory_order_relaxed);
    strength_.store(strength < 0 ? 0 : (strength > 100 ? 100 : strength),
                    std::memory_order_relaxed);
}

std::pair<const float*, std::size_t> DspStage::Process(const float* in, std::size_t count) {
    const bool ns = ns_on_.load(std::memory_order_relaxed);
    const bool agc = agc_on_.load(std::memory_order_relaxed);
    if (count == 0) {
        return {in, 0};
    }
    if (!ns && !agc) {
        return {in, count};
    }
    if (out_.size() < count) {
        // First-seen larger callback: grow the scratch exactly once.
        out_.resize(count);
    }
    std::size_t emitted = count;
    if (ns) {
        const int strength = strength_.load(std::memory_order_relaxed);
        emitted = ns_.Process(in, out_.data(), count, NoiseSuppressor::Beta(strength),
                              NoiseSuppressor::GainFloor(strength));
    } else {
        std::memcpy(out_.data(), in, count * sizeof(float));
    }
    if (agc && emitted > 0) {
        agc_.Process(out_.data(), emitted);
    }
    return {out_.data(), emitted};
}

std::pair<const float*, std::size_t> DspStage::Flush() {
    if (!ns_on_.load(std::memory_order_relaxed)) {
        // Only the AGC enabled: zero emission lag, nothing held back.
        return {flush_.data(), std::size_t{0}};
    }
    const int strength = strength_.load(std::memory_order_relaxed);
    const std::size_t drained =
        ns_.Flush(flush_.data(), flush_.size(), NoiseSuppressor::Beta(strength),
                  NoiseSuppressor::GainFloor(strength));
    if (drained > 0 && agc_on_.load(std::memory_order_relaxed)) {
        agc_.Process(flush_.data(), drained);
    }
    return {flush_.data(), drained};
}

void DspStage::ResetPipe() {
    ns_.ResetPipe();
    agc_.Reset();
}

}  // namespace lwf::dsp
