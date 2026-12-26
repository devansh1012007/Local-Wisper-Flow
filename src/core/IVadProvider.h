#pragma once

#include <vector>

// #32: amplitude floor shared by every "was there audio energy?" decision -
// a sample whose absolute value exceeds this counts as energy. It is the bar
// VadGate's null-VAD heuristic has always applied (a chunk with no provider
// scored as speech when any sample crossed it) and, since the
// vad-never-fires fix, the bar the engine consults on a push-to-talk release
// that never saw VAD speech. Extracted from the literal both paths used so
// the two cannot drift apart; changing it is a calibration decision.
constexpr float kVadAmplitudeFloor = 0.002f;

class IVadProvider {
public:
    virtual ~IVadProvider() = default;

    virtual bool IsSpeech(const std::vector<float>& audio_chunk) = 0;
};
