#pragma once

#include <vector>

// Speech-activity seam the engine scores its capture windows against.
// VAD contract: IsSpeech() consumes fixed 512-sample windows at 16 kHz
// (see SileroVadProvider::kRequiredChunkSamples /
// DictationEngine::kVadWindowSamples - both pin the same size).

// #32/#22: amplitude floor shared by every "was there audio energy?" and
// null-VAD window-scoring decision - an analysis window holding a sample
// beyond it counts as speech. The engine's push-to-talk release fallback
// and the null-VAD quiet-speech window scoring use this single definition
// so the heuristic cannot drift between the no-VAD paths. Changing it is a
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
};
