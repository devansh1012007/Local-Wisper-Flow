#pragma once

#include "Fakes.h"

#include "core/DictationCleanup.h"
#include "core/DictationEngine.h"
#include "core/DictationFSM.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/TextPipeline.h"

#include <chrono>
#include <memory>
#include <string>
#include <thread>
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

// Issue #25: ends a session whose PttRelease armed the tail window, for
// tests that post the release manually instead of via PressAndSpeak. Safe
// to call on an already-ended session (a Tick at IDLE is a no-op).
inline void FinishReleaseHangover(Harness& h, DictationEngine& engine) {
    h.clock.Advance(h.settings.release_hangover_ms + 1);
    engine.ProcessOne(0);
}

// Issue #25: started-worker variant. With a live worker thread only the
// worker's own Tick() ends the session once the deadline passes, and the
// FakeClock never advances on its own - so keep nudging the (atomic) fake
// clock past the deadline until the FSM settles in IDLE. Order-agnostic:
// it keeps advancing whether or not the worker has handled the release yet.
inline bool AdvanceClockUntilIdle(FakeClock& clock, DictationFSM& fsm,
                                  int budget_ms = 2000) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (fsm.GetCurrentState() == State::IDLE) {
            return true;
        }
        clock.Advance(50);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return fsm.GetCurrentState() == State::IDLE;
}

inline void PressAndSpeak(Harness& h, DictationEngine& engine) {
    engine.PostEvent(EngineEventType::PttPress);
    engine.ProcessOne(0);
    h.Speak();
    engine.PostEvent(EngineEventType::PttRelease);
    engine.ProcessOne(0);
    // Issue #25: the release above arms the tail window (the default
    // release_hangover_ms is 200); the fake clock never advances on its own,
    // so push it past the deadline and run one more engine turn to end the
    // session - the exact production shape (the worker's Tick fires it).
    FinishReleaseHangover(h, engine);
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

