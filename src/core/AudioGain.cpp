#include "core/AudioGain.h"

#include <algorithm>
#include <cmath>

namespace AudioGain {

namespace {

constexpr double kTargetRms = 0.1;
constexpr double kPeakLimit = 0.95;
constexpr double kMaxGain = 12.0;
constexpr double kMinSpeechRatio = 0.15;
constexpr double kNoiseFloorRms = 0.002;

}

std::vector<float> NormalizeLoudness(const std::vector<float>& pcm, bool enabled,
                                     double speech_ratio) {
    if (!enabled || pcm.empty()) {
        return pcm;
    }
    if (speech_ratio < kMinSpeechRatio) {
        return pcm;
    }

    double sum_squares = 0.0;
    float peak = 0.0f;
    for (const float sample : pcm) {
        sum_squares += static_cast<double>(sample) * static_cast<double>(sample);
        peak = std::max(peak, std::fabs(sample));
    }
    const double rms = std::sqrt(sum_squares / static_cast<double>(pcm.size()));
    if (rms < kNoiseFloorRms || rms >= kTargetRms) {
        return pcm;
    }

    double gain = std::min(kTargetRms / rms, kMaxGain);
    // RMS-only gain can be much larger than the signal's transient headroom.
    // Clamping individual samples to +/-0.95 then flattens peaks and changes
    // waveform shape. Limit the single uniform gain by the observed peak so
    // every sample retains its relative amplitude (including transients).
    if (peak > 0.0f) {
        gain = std::min(gain, kPeakLimit / static_cast<double>(peak));
    }

    std::vector<float> out;
    out.reserve(pcm.size());
    for (const float sample : pcm) {
        const double amplified = static_cast<double>(sample) * gain;
        // Retain a tiny floating-point safety clamp; the peak-aware gain
        // calculation keeps normal finite PCM strictly inside this bound.
        out.push_back(static_cast<float>(std::clamp(amplified, -kPeakLimit, kPeakLimit)));
    }
    return out;
}

}
