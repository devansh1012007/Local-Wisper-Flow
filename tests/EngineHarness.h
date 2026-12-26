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

// #27: exact-match status counter. HasStatus answers "at least once"; the
// busy-cue contract is "exactly once per press", which needs a real count
// over the whole session's status log.
inline int CountStatusExact(const std::vector<std::string>& statuses, const std::string& exact) {
    int count = 0;
    for (const std::string& status : statuses) {
        if (status == exact) {
            ++count;
        }
    }
    return count;
}

// #27: one full dictation whose FakeStt::Transcribe posts the given event
// types while the engine sits inside StopAndTranscribe - the busy window
// (TRANSCRIBING/POSTPROCESSING/EMITTING) the issue describes. The events
// land in the queue and stay queued for the caller to drain after the
// session returns to IDLE. Same-thread ProcessOne drive, so the caller can
// clear h.stt.on_transcribe between sessions without a race (same note as
// the cancel-during-transcription tests in test_fix_fb.cpp).
inline void DictatePostingDuringTranscription(Harness& h, DictationEngine& engine,
                                              std::vector<EngineEventType> types) {
    h.stt.on_transcribe = [&engine, types]() {
        for (const EngineEventType type : types) {
            engine.PostEvent(type);
        }
    };
    PressAndSpeak(h, engine);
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

