#pragma once

// Issue #49: portable VAD / noise-floor calibration math (pure, no I/O).
//
// The input is what a two-segment capture measures: a few seconds of room
// silence (the noise floor) and a few seconds of normal speech, reduced to
// per-segment amplitude statistics by ComputeSegmentStats. The output is a
// suggested `vad_threshold` value (the Silero speech-PROBABILITY bar the
// engine's VAD provider compares every 512-sample window against - see
// SileroVadProvider::IsSpeech: output_probability > threshold_), an
// optional quiet_speech_boost gain hint, and a quality verdict.
//
// Why the mapping is level-based and not an amplitude midpoint: the issue's
// "midpoint between noise ceiling and speech floor" lands in AMPLITUDE space,
// while vad_threshold gates speech PROBABILITIES. Silero scores room tone
// near 0.0-0.3 and clear speech near 0.9-1.0, so a raw amplitude midpoint
// (e.g. 0.16 for a 0.02 noise ceiling and a 0.3 speech peak) would sit
// squarely inside the noise band and make the gate fire on silence. The
// calibration instead biases the probability bar around the proven default
// (0.6) using the two absolute levels it measured:
//   - quiet speech (low mic gain) lowers the bar so quiet windows still
//     score as speech;
//   - a loud noise floor raises the bar so ambient windows stay below it.
// The suggestion is clamped to [0.05, 0.95] as the issue specifies.
//
// VAD inference probabilities are NOT exposed per window today
// (IVadProvider::IsSpeech returns a bool), so amplitudes are the only
// measurable calibration signal - documented honestly here and in the
// capture harness (audio/VadCalibrator.h).

#include <cstddef>
#include <string>
#include <vector>

namespace vadcal {

// Amplitude statistics of one captured segment (silence or speech).
struct SegmentStats {
    double peak = 0.0;           // max |sample| in the segment
    double rms = 0.0;            // quadratic mean of the finite samples
    std::size_t samples = 0;     // count of finite samples that fed both
};

// Quality verdict for the captured pair (one is reported; priority is
// NoSeparation > Clipping > TooNoisy > TooQuiet > Ok because each earlier
// class makes the later ones' suggestions meaningless or unsafe).
enum class Verdict {
    Ok,            // healthy separation - the suggestion is trustworthy
    TooQuiet,      // speech RMS very low - check the input gain; boost hinted
    TooNoisy,      // silence segment carries a loud noise floor
    Clipping,      // speech segment hit (near) full scale - lower the input gain
    NoSeparation,  // speech not measurably above the noise ceiling - refuse
};

struct Suggestion {
    double vad_threshold = 0.6;      // clamped to [kMinSuggestion, kMaxSuggestion]
    bool quiet_speech_boost = false;  // gain hint for the quiet_speech_boost key
    Verdict verdict = Verdict::Ok;
};

// Suggestion clamps (the issue's 0.05-0.95 window; the schema row itself
// allows 0.0-1.0, but a calibration result never suggests the extremes).
inline constexpr double kMinSuggestion = 0.05;
inline constexpr double kMaxSuggestion = 0.95;
// The schema default mirrored here so the "no adjustment needed" case keeps
// the shipped, tested default rather than a near-copy of it.
inline constexpr double kDefaultThreshold = 0.6;

// Reduces one captured segment to its amplitude statistics. Non-finite
// samples (a pathological capture value) are skipped rather than poisoning
// the RMS; an empty segment yields the all-zero stats.
SegmentStats ComputeSegmentStats(const std::vector<float>& pcm);

// The pure calibration decision: measured noise-floor stats + measured
// speech stats -> suggested threshold, gain hint and verdict. Pure and
// total: any stats pair yields a clamped suggestion (empty/zero segments
// resolve to the NoSeparation refusal verdict, never a write).
Suggestion Calibrate(const SegmentStats& silence, const SegmentStats& speech);

// Clamp guard applied to every suggestion (kept as its own function so the
// bound itself is unit-pinned even while the current mapping stays inside it).
double ClampSuggestion(double threshold);

// One-line human guidance for a verdict (shown by the calibrate CLI/TUI
// surfaces verbatim; ASCII only, fits a status line).
std::string VerdictAdvice(Verdict verdict);

}  // namespace vadcal
