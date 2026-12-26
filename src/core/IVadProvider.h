#pragma once

#include <vector>

// Speech-activity seam the engine scores its capture windows against.
// VAD contract: IsSpeech() consumes fixed 512-sample windows at 16 kHz
// (see SileroVadProvider::kRequiredChunkSamples / VadGate::kChunkSamples /
// DictationEngine::kVadWindowSamples - all three pin the same size).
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
