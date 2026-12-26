#pragma once

#include <vector>

// Speech-activity seam the engine scores its capture windows against.
// VAD contract: IsSpeech() consumes fixed 512-sample windows at 16 kHz
// (see SileroVadProvider::kRequiredChunkSamples / VadGate::kChunkSamples /
// DictationEngine::kVadWindowSamples - all three pin the same size).

// #32: amplitude floor shared by every "was there audio energy?" decision -
// a sample whose absolute value exceeds this counts as energy. It is the bar
// VadGate's null-VAD heuristic has always applied (a chunk with no provider
// scored as speech when any sample crossed it) and, since the
// vad-never-fires fix, the bar the engine consults on a push-to-talk release
// that never saw VAD speech. Extracted from the literal both paths used so
// the two cannot drift apart; changing it is a calibration decision.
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
