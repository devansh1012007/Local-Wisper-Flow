#pragma once

#include <cmath>
#include <vector>

// Speech-activity seam the engine scores its capture windows against.
// VAD contract: IsSpeech() consumes fixed 512-sample windows at 16 kHz
// (see SileroVadProvider::kRequiredChunkSamples /
// DictationEngine::kVadWindowSamples - both pin the same size).

// #22: amplitude floor used only by the null-VAD window scorer and its
// speech-ratio accounting. It is deliberately NOT sufficient evidence for
// the no-speech rescue path: one ambient-noise peak above 0.002 used to force
// arbitrary Whisper output into the focused application.
inline constexpr float kVadAmplitudeFloor = 0.002f;

// #140: calibrated RMS threshold for a single VAD-negative 512-sample
// window. A release fallback additionally requires sustained qualifying
// windows for kQuietSpeechMinimumDurationMs; this prevents isolated clicks
// or low-level room noise from triggering transcription.
inline constexpr float kQuietSpeechRmsFloor = 0.012f;
inline constexpr int kQuietSpeechMinimumDurationMs = 200;

inline bool HasCalibratedQuietSpeechEnergy(const std::vector<float>& samples) {
    if (samples.empty()) {
        return false;
    }
    double sum_squares = 0.0;
    for (const float sample : samples) {
        const double value = static_cast<double>(sample);
        sum_squares += value * value;
    }
    const double rms = std::sqrt(sum_squares / static_cast<double>(samples.size()));
    return rms >= static_cast<double>(kQuietSpeechRmsFloor);
}
class IVadProvider {
public:
    virtual ~IVadProvider() = default;

    // Scores one fixed 512-sample window; true means the window is speech.
    virtual bool IsSpeech(const std::vector<float>& audio_chunk) = 0;

    // Clears per-stream state (recurrent state, trailing context) so the
    // first windows of a new session are not scored against the previous
    // one. Called once per session from DictationEngine::BeginCapture()
    // (issue #21). Default no-op: a stateless provider has nothing to clear.
    virtual void Reset() {}

    // Issue #49 (one-click VAD calibration): live threshold update. Called
    // through DictationEngine::SetVadThreshold() when the daemon's SIGHUP
    // reload applies a new vad_threshold to a running engine, so the next
    // scored window uses the new bar without a restart. Implementations must
    // be safe against a concurrent IsSpeech() call. Default no-op: providers
    // without a tunable threshold (the null-VAD amplitude heuristic, test
    // fakes) have nothing to change.
    virtual void SetThreshold(float threshold) { (void)threshold; }
};
