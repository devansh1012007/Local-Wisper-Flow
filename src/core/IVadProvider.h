#pragma once

#include <vector>

// Issue #22: the amplitude floor the no-VAD fallbacks share - any analysis
// window holding a sample beyond it counts as speech. VadGate's null-VAD
// branch (previously a hardcoded 0.002f) and DictationEngine's null-VAD
// quiet-speech window scoring both use this single definition so the
// heuristic cannot drift between the two no-VAD paths.
inline constexpr float kVadAmplitudeFloor = 0.002f;

class IVadProvider {
public:
    virtual ~IVadProvider() = default;

    virtual bool IsSpeech(const std::vector<float>& audio_chunk) = 0;
};
