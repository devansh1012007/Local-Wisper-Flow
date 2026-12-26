#pragma once

#include "Fakes.h"

#include "core/DictationCleanup.h"
#include "core/DictationEngine.h"
#include "core/DictationFSM.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/TextPipeline.h"

#include <memory>
#include <string>
#include <vector>

namespace lwf_test {

constexpr int kChunkSamples = 512;

struct Harness {
    FakeClock clock;
    FakeAudioCapture capture;
    ScriptedVad vad{false};
    FakeStt stt;
    PassthroughLlm llm;
    DictationCleanup cleanup{&llm};
    TextPipeline pipeline{cleanup};
    RecordingInjector injector;
    DictationFSM fsm;
    RecordingSink sink;
    EngineSettings settings;

    void Speak(int chunks = 4) {
        vad.SetSpeech(true);
        const std::vector<float> chunk(kChunkSamples, 0.3f);
        for (int i = 0; i < chunks; ++i) {
            // W01-3: min_hold_ms (default 250) now gates CAPTURING releases,
            // so a full Speak() must span more than the default minimum hold
            // (4 x 80 ms = 320 ms) or every PressAndSpeak session would be
            // discarded as a too-short hold.
            clock.Advance(80);
            capture.Append(chunk);
        }
    }

    void Silence(int chunks = 2) {
        vad.SetSpeech(false);
        const std::vector<float> chunk(kChunkSamples, 0.0f);
        for (int i = 0; i < chunks; ++i) {
            clock.Advance(30);
            capture.Append(chunk);
        }
    }

    // #32: quiet audio - the VAD never scores it as speech, but the samples
    // carry energy above the shared null-VAD amplitude floor (the same bar
    // VadGate's fallback heuristic and the engine's release fallback use).
    // Mirrors Speak()'s cadence (4 x 80 ms = 320 ms) so a full Quiet() spans
    // both the default minimum hold and min_tap_samples; pass a smaller
    // amplitude to drop below the floor.
    void Quiet(int chunks = 4, float amplitude = kVadAmplitudeFloor * 1.25f) {
        vad.SetSpeech(false);
        const std::vector<float> chunk(kChunkSamples, amplitude);
        for (int i = 0; i < chunks; ++i) {
            clock.Advance(80);
            capture.Append(chunk);
        }
    }
};

inline std::unique_ptr<DictationEngine> MakeEngine(Harness& h) {
    return std::make_unique<DictationEngine>(h.capture, &h.vad, h.stt, h.pipeline,
                                                  h.injector, h.fsm, h.clock, h.sink, h.settings);
}

inline void PressAndSpeak(Harness& h, DictationEngine& engine) {
    engine.PostEvent(EngineEventType::PttPress);
    engine.ProcessOne(0);
    h.Speak();
    engine.PostEvent(EngineEventType::PttRelease);
    engine.ProcessOne(0);
}

inline bool HasStatus(const std::vector<std::string>& statuses, const std::string& needle) {
    for (const std::string& status : statuses) {
        if (status.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

}

