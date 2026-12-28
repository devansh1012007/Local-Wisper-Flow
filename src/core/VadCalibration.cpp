#include "core/VadCalibration.h"

#include <algorithm>
#include <cmath>

namespace vadcal {
namespace {

// --- level thresholds (documented constants, mirrored by the unit pins) ---
// Speech RMS below this is "too quiet" (verdict): the mic input gain is
// probably wrong, and even a lowered probability bar is guesswork.
constexpr double kTooQuietRms = 0.004;
// Speech RMS below this earns the quiet_speech_boost gain hint: the engine's
// loudness normalization (AudioGain::NormalizeLoudness) then boosts the
// transcription input.
constexpr double kBoostHintRms = 0.01;
// The quiet-side sensitivity: speech RMS at or above kQuietSensitivityRms
// needs no lowering; below it the suggestion slides down by up to
// kQuietPenalty (at RMS 0). 0.02 RMS is a comfortably audible speech level
// for a 16 kHz capture at unit gain.
constexpr double kQuietSensitivityRms = 0.02;
constexpr double kQuietPenalty = 0.15;
// The noise-side sensitivity: silence RMS at or below kNoisySensitivityRms
// (a quiet room) needs no raising; above it the suggestion slides up by up
// to kNoisePenalty (at RMS 0.05, a genuinely loud constant noise floor).
constexpr double kNoisySensitivityRms = 0.005;
constexpr double kNoiseSensitivitySpan = 0.045;
constexpr double kNoisePenalty = 0.15;
// A peak at (near) full scale in the speech segment: the mic/driver clips,
// and no threshold choice fixes distorted audio.
constexpr double kClipCeiling = 0.995;
// Silence RMS at or above this is a loud enough room tone to warn about even
// when the separation itself is fine.
constexpr double kTooNoisyRms = 0.02;

double Clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

// The silence segment's peak is the measured noise ceiling; speech must be
// measurably louder than that (RMS vs the ceiling) for any threshold
// suggestion to be meaningful.
bool Separated(const SegmentStats& silence, const SegmentStats& speech) {
    return speech.rms > silence.peak;
}

}  // namespace

SegmentStats ComputeSegmentStats(const std::vector<float>& pcm) {
    SegmentStats stats;
    double sum_squares = 0.0;
    for (const float sample : pcm) {
        if (!std::isfinite(sample)) {
            continue;  // pathological capture value: skip, do not poison the RMS
        }
        stats.peak = std::max(stats.peak, static_cast<double>(std::fabs(sample)));
        sum_squares += static_cast<double>(sample) * static_cast<double>(sample);
        ++stats.samples;
    }
    stats.rms = stats.samples == 0
                    ? 0.0
                    : std::sqrt(sum_squares / static_cast<double>(stats.samples));
    return stats;
}

double ClampSuggestion(double threshold) {
    if (!std::isfinite(threshold)) {
        return kDefaultThreshold;  // a non-finite input cannot be a suggestion
    }
    return std::clamp(threshold, kMinSuggestion, kMaxSuggestion);
}

Suggestion Calibrate(const SegmentStats& silence, const SegmentStats& speech) {
    Suggestion suggestion;

    // Priority 1: refuse when the speech segment is not measurably above the
    // noise ceiling (the user probably did not speak, or the mic captured
    // nothing). No value is written for this verdict - the caller decides
    // through the pure policy helpers (cli::calibrate::ShouldPersist).
    if (!Separated(silence, speech)) {
        suggestion.verdict = Verdict::NoSeparation;
        suggestion.vad_threshold = ClampSuggestion(kDefaultThreshold);
        suggestion.quiet_speech_boost = false;
        return suggestion;
    }

    // Level-based sensitivity mapping around the shipped default (see the
    // header comment for why this is not an amplitude midpoint).
    suggestion.vad_threshold = kDefaultThreshold;
    const double quiet = Clamp01((kQuietSensitivityRms - speech.rms) / kQuietSensitivityRms);
    suggestion.vad_threshold -= kQuietPenalty * quiet;
    const double noise =
        Clamp01((silence.rms - kNoisySensitivityRms) / kNoiseSensitivitySpan);
    suggestion.vad_threshold += kNoisePenalty * noise;
    suggestion.vad_threshold = ClampSuggestion(suggestion.vad_threshold);

    // Gain hint: quiet (but present) speech earns the engine's quiet-speech
    // loudness normalization; the key itself stays restart-only on Linux and
    // the callers must say so.
    suggestion.quiet_speech_boost = speech.rms < kBoostHintRms;

    // Remaining verdict classes in priority order; the suggestion itself
    // stays valid (clamped) for every one of them.
    if (speech.peak >= kClipCeiling) {
        suggestion.verdict = Verdict::Clipping;
    } else if (silence.rms >= kTooNoisyRms) {
        suggestion.verdict = Verdict::TooNoisy;
    } else if (speech.rms < kTooQuietRms) {
        suggestion.verdict = Verdict::TooQuiet;
    } else {
        suggestion.verdict = Verdict::Ok;
    }
    return suggestion;
}

std::string VerdictAdvice(Verdict verdict) {
    switch (verdict) {
        case Verdict::Ok:
            return "room and mic look healthy - suggestion applied";
        case Verdict::TooQuiet:
            return "speech is very quiet - raise the system input gain and "
                   "re-run if transcription misses words";
        case Verdict::TooNoisy:
            return "noisy room - the higher bar keeps ambient noise out; "
                   "consider reducing background noise";
        case Verdict::Clipping:
            return "clipping detected - lower the system input gain and "
                   "re-run calibration";
        case Verdict::NoSeparation:
            return "speech was not measurably louder than the silence "
                   "segment - nothing was written; re-run and speak normally";
    }
    return std::string();
}

}  // namespace vadcal
