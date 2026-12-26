#pragma once

#include <vector>

// Speech-activity seam the engine scores its capture windows against.
// VAD contract: IsSpeech() consumes fixed 512-sample windows at 16 kHz
// (see SileroVadProvider::kRequiredChunkSamples / VadGate::kChunkSamples /
// DictationEngine::kVadWindowSamples - all three pin the same size).

// #32/#22: amplitude floor shared by every "was there audio energy?" and
// null-VAD window-scoring decision - an analysis window holding a sample
// beyond it counts as speech. VadGate's null-VAD branch (previously a
// hardcoded 0.002f), the engine's push-to-talk release fallback, and the
// null-VAD quiet-speech window scoring all use this single definition so
// the heuristic cannot drift between the no-VAD paths. Changing it is a
// calibration decision.
inline constexpr float kVadAmplitudeFloor = 0.002f;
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
