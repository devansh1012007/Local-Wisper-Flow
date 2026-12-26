#include "Fakes.h"

#include "EngineHarness.h"

#include "core/CommandModeController.h"
#include "core/DictationEngine.h"
#include "core/IToneFeedback.h"
#include "core/ToneGenerator.h"

#include <doctest/doctest.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace lwf_test;

class RecordingTones final : public IToneFeedback {
public:
    void Play(const ToneGenerator::ToneSpec& spec, double volume) override {
        specs.push_back(spec);
        volumes.push_back(volume);
    }

    std::vector<ToneGenerator::ToneSpec> specs;
    std::vector<double> volumes;
};

// #27 P2: selection-capture fake for the command-mode busy cases (same
// shape as test_command.cpp's FakeSelectionCapture; it counts so a stale
// command-mode event that began a capture would be observable).
class CountingSelectionCapture final : public ISelectionCapture {
public:
    std::optional<std::string> selection = std::string("some selected text");
    int capture_count = 0;
    int restore_count = 0;

    std::optional<std::string> CaptureSelection() override {
        ++capture_count;
        return selection;
    }

    void RestoreClipboard() override { ++restore_count; }
};

#ifdef __linux__
int CountThreads() {
    std::ifstream file("/proc/self/status");
    std::string line;
    while (std::getline(file, line)) {
        if (line.rfind("Threads:", 0) == 0) {
            std::istringstream stream(line.substr(8));
            int count = 0;
            stream >> count;
            return count;
        }
    }
    return -1;
}
#endif

}

TEST_CASE("press and release dictates and injects cleaned text") {
    Harness h;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(engine->LastText() == "hello world");
    CHECK(h.stt.transcribe_count == 1);
    CHECK(HasStatus(h.sink.statuses, "injected"));
}

TEST_CASE("tap shorter than the minimum hold is ignored") {
    Harness h;
    h.settings.min_hold_ms = 250;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.clock.Advance(50);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("silence-only recording is discarded") {
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.clock.Advance(300);
    h.Silence();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "discarded"));
}

TEST_CASE("stt failure returns fsm to idle and emits an error event") {
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);

    CHECK(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    REQUIRE(h.sink.errors.size() == 1);
    CHECK(h.sink.errors[0] == ErrorCode::SttFailed);
}

TEST_CASE("injector failure returns fsm to idle and emits an error event") {
    Harness h;
    h.injector.fail = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    REQUIRE(h.sink.errors.size() == 1);
    CHECK(h.sink.errors[0] == ErrorCode::InjectFailed);
}

TEST_CASE("hands-free silence auto-stop finishes the dictation") {
    Harness h;
    h.settings.hands_free_silence_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);
    h.Speak();
    h.clock.Advance(250);
    engine->ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("max recording timeout stops and transcribes") {
    Harness h;
    h.settings.max_recording_ms = 1000;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    h.clock.Advance(1500);
    engine->ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("armed timeout stops the mic and clears hands-free") {
    // R01-1: the ARMED-timeout branch used to fire a bare TIMEOUT trigger -
    // "stopped" - while leaving the capture running and the recording
    // growing. It now routes through DiscardCapture, which stops the device.
    // R01-4: the stale hands-free flag must not auto-end the next session.
    Harness h;
    h.settings.max_recording_ms = 1000;
    h.settings.hands_free_silence_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::ARMED);
    h.clock.Advance(1500);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.capturing.load() == false);  // mic actually stopped
    CHECK(HasStatus(h.sink.statuses, "no speech detected"));

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    h.clock.Advance(250);  // past hands_free_silence_ms
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);  // stale flag would auto-stop
}

TEST_CASE("cancel during capturing discards audio and injects nothing") {
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("cancel during transcribing prevents injection even if stt returns later") {
    Harness h;
    auto engine = MakeEngine(h);
    h.stt.on_transcribe = [&]() { engine->RequestCancel(); };

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "cancelled"));
}

TEST_CASE("two hundred consecutive dictations leave thread count and buffers flat") {
#ifdef __linux__
    Harness h;
    auto engine = MakeEngine(h);

    const int threads_before = CountThreads();
    REQUIRE(threads_before > 0);

    for (int i = 0; i < 200; ++i) {
        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        h.Speak(4);
        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        REQUIRE(h.injector.injected.size() == static_cast<std::size_t>(i + 1));
        CHECK(h.capture.start_count == i + 1);
    }

    const int threads_after = CountThreads();
    CHECK(threads_after == threads_before);
    CHECK(h.capture.RecordedSampleCount() == static_cast<std::size_t>(4 * kChunkSamples));
#else
    CHECK(true);
#endif
}

TEST_CASE("double tap ptt activates hands-free mode through the tracker") {
    Harness h;
    h.settings.hands_free_silence_ms = 200;
    auto engine = MakeEngine(h);

    HotkeyTracker tracker;
    auto ptt = HotkeyBinding::Parse("Ctrl+Win", BindingRole::PushToTalk);
    REQUIRE(ptt.has_value());
    tracker.SetBindings({*ptt});

    RawKeyEvent down{HotkeyBinding::kCtrl, true, false, 1'000'000};
    RawKeyEvent win_down{HotkeyBinding::kWin, true, false, 1'000'010};
    RawKeyEvent win_up{HotkeyBinding::kWin, false, false, 1'000'050};
    RawKeyEvent ctrl_up{HotkeyBinding::kCtrl, false, false, 1'000'060};

    for (const RawKeyEvent* event : {&down, &win_down, &win_up, &ctrl_up}) {
        const TrackerResult result = tracker.Feed(*event);
        for (const EngineEvent& engine_event : result.events) {
            engine->PostEvent(engine_event.type);
        }
    }
    engine->ProcessOne(0);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);

    std::int64_t base = 1'000'100;
    RawKeyEvent down2{HotkeyBinding::kCtrl, true, false, base};
    RawKeyEvent win_down2{HotkeyBinding::kWin, true, false, base + 10};
    for (const RawKeyEvent* event : {&down2, &win_down2}) {
        const TrackerResult result = tracker.Feed(*event);
        for (const EngineEvent& engine_event : result.events) {
            engine->PostEvent(engine_event.type);
        }
    }
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::ARMED);

    h.Speak();
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);
    h.clock.Advance(250);
    engine->ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("cancel fires the fsm cancel trigger from capturing and transcribing") {
    SUBCASE("capturing") {
        Harness h;
        auto engine = MakeEngine(h);
        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        h.Speak();
        engine->PostEvent(EngineEventType::Cancel);
        engine->ProcessOne(0);
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
        CHECK(HasStatus(h.sink.statuses, "cancelled"));
    }
    SUBCASE("transcribing") {
        Harness h;
        auto engine = MakeEngine(h);
        h.stt.on_transcribe = [&] { engine->RequestCancel(); };
        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        h.Speak();
        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
        CHECK(HasStatus(h.sink.statuses, "cancelled"));
    }
}

TEST_CASE("paste last re-injects the last cleaned text") {
    Harness h;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    REQUIRE(h.injector.injected.size() == 1);
    const std::string first = h.injector.injected[0];

    engine->PostEvent(EngineEventType::PasteLast);
    engine->ProcessOne(0);
    REQUIRE(h.injector.injected.size() == 2);
    CHECK(h.injector.injected[1] == first);
    CHECK(HasStatus(h.sink.statuses, "pasted last transcript"));
}

TEST_CASE("paste last with empty history reports nothing to paste") {
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PasteLast);
    engine->ProcessOne(0);
    CHECK(h.injector.injected.empty());
    CHECK(HasStatus(h.sink.statuses, "nothing to paste"));
}

TEST_CASE("set settings applies live without a restart") {
    // CR-005: SetSettings pushes a settings copy into the live engine. Every
    // read takes a snapshot, so tone volume and hold timing follow the new
    // values immediately (the full behavioural pin lives in the
    // test_tone_volume_live orphan test once it is wired into the build).
    Harness h;
    h.settings.sound_enabled = true;
    h.settings.sound_volume = 0.3;
    h.settings.min_hold_ms = 250;
    auto engine = MakeEngine(h);
    RecordingTones tones;
    engine->SetToneFeedback(&tones);

    // First dictation: start + stop tones at the startup volume.
    PressAndSpeak(h, *engine);
    REQUIRE(tones.volumes.size() == 2);
    CHECK(tones.volumes[0] == doctest::Approx(0.3));
    CHECK(tones.volumes[1] == doctest::Approx(0.3));

    EngineSettings updated = h.settings;
    updated.sound_volume = 0.95;
    updated.min_hold_ms = 1000;
    engine->SetSettings(updated);

    // A 50 ms release is now shorter than the LIVE minimum hold time, so the
    // session is discarded - and its start tone uses the live volume.
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.clock.Advance(50);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    REQUIRE(tones.volumes.size() == 3);
    CHECK(tones.volumes[2] == doctest::Approx(0.95));
    CHECK(HasStatus(h.sink.statuses, "tap shorter than the minimum hold time"));
    CHECK(h.injector.injected.size() == 1);  // only the first dictation
}

// ---------------------------------------------------------------------------
// Issue #27: a hotkey press during transcription loses the next dictation
// ---------------------------------------------------------------------------

TEST_CASE("press during transcription gets exactly one busy cue and starts no session") {
    Harness h;
    auto engine = MakeEngine(h);
    // The production press shape: the hotkey poller calls PostEvent while
    // the worker is still inside StopAndTranscribe. The fake STT posts the
    // press from inside Transcribe - the same in-busy shape the cancel
    // tests use.
    DictatePostingDuringTranscription(h, *engine, {EngineEventType::PttPress});
    REQUIRE(h.injector.injected.size() == 1);

    // The cue is visible at post time - while the engine is busy, not after
    // it - and fires exactly once for the one press.
    CHECK(CountStatusExact(h.sink.statuses, "busy during transcription, press ignored") == 1);

    // Drain the stale press: it must not start a delayed session over audio
    // that was never captured (pre-fix it began capture and the paired
    // release immediately discarded it).
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count == 1);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.stt.transcribe_count == 1);
    CHECK_FALSE(engine->ProcessOne(0));  // queue is fully drained
}

TEST_CASE("release during transcription wedges nothing") {
    Harness h;
    auto engine = MakeEngine(h);
    DictatePostingDuringTranscription(h, *engine, {EngineEventType::PttRelease});
    REQUIRE(h.injector.injected.size() == 1);

    // The stray release drains as a no-op: no session, no extra capture
    // start/stop, and no cue (the cue is per press; this was not one).
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count == 1);
    CHECK(h.capture.stop_count == 1);
    CHECK(h.stt.transcribe_count == 1);
    CHECK_FALSE(HasStatus(h.sink.statuses, "busy"));

    // The drained event leaves the next dictation unaffected.
    h.stt.on_transcribe = nullptr;
    PressAndSpeak(h, *engine);
    REQUIRE(h.injector.injected.size() == 2);
}

TEST_CASE("press and release during transcription leave no stale session and the next press works") {
    Harness h;
    auto engine = MakeEngine(h);
    // The issue's exact interleaving: the user presses AND releases the PTT
    // key while the worker is still finishing the previous dictation.
    DictatePostingDuringTranscription(
        h, *engine, {EngineEventType::PttPress, EngineEventType::PttRelease});
    REQUIRE(h.injector.injected.size() == 1);

    // Drain the stale pair: exactly one cue, no phantom capture, no
    // delayed discard, empty queue afterwards.
    engine->ProcessOne(0);
    engine->ProcessOne(0);
    CHECK_FALSE(engine->ProcessOne(0));
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count == 1);
    CHECK(h.capture.stop_count == 1);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.stt.transcribe_count == 1);
    CHECK(CountStatusExact(h.sink.statuses, "busy during transcription, press ignored") == 1);
    CHECK_FALSE(HasStatus(h.sink.statuses, "discarded"));

    // The next press after idle works normally.
    h.stt.on_transcribe = nullptr;
    PressAndSpeak(h, *engine);
    REQUIRE(h.injector.injected.size() == 2);
    CHECK(h.capture.start_count == 2);
}

TEST_CASE("each press during transcription gets its own single busy cue") {
    Harness h;
    auto engine = MakeEngine(h);
    // Two presses land while busy: two cues (one per press), never a burst
    // of error spam for either.
    DictatePostingDuringTranscription(
        h, *engine, {EngineEventType::PttPress, EngineEventType::PttPress});
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(CountStatusExact(h.sink.statuses, "busy during transcription, press ignored") == 2);

    engine->ProcessOne(0);
    engine->ProcessOne(0);
    CHECK_FALSE(engine->ProcessOne(0));
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count == 1);
}

TEST_CASE("toggle during transcription gets exactly one busy cue and starts no hands-free session") {
    Harness h;
    h.settings.hands_free_silence_ms = 200;
    auto engine = MakeEngine(h);
    // A hands-free toggle hotkey pressed while the worker finishes the
    // previous dictation: pre-fix the stale toggle popped after IDLE and
    // started a phantom hands-free session over audio never spoken (#27
    // via the toggle path).
    DictatePostingDuringTranscription(h, *engine, {EngineEventType::Toggle});
    REQUIRE(h.injector.injected.size() == 1);

    CHECK(CountStatusExact(h.sink.statuses, "busy during transcription, toggle ignored") == 1);

    // Drain the stale toggle: no hands-free capture may start.
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count == 1);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.stt.transcribe_count == 1);
    CHECK_FALSE(engine->ProcessOne(0));

    // hands_free_ stayed false: the next PTT session must not be auto-ended
    // by a stale flag once its speech pauses (R01-4 observable pattern).
    h.stt.on_transcribe = nullptr;
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    h.clock.Advance(250);  // past hands_free_silence_ms
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);
    CHECK(h.capture.start_count == 2);
}

TEST_CASE("command mode during transcription gets exactly one busy cue and captures no selection") {
    Harness h;
    auto engine = MakeEngine(h);
    CountingSelectionCapture selection;
    ScriptedLlm command_llm;
    CommandModeController controller(selection, &command_llm, h.injector);
    engine->SetCommandController(&controller);

    // A command-mode hotkey pressed while the worker is busy finishing: the
    // stale event must not capture a selection or hijack a session after
    // IDLE. Its own IDLE-guard stays as defense in depth; this is the
    // post-time mark.
    DictatePostingDuringTranscription(h, *engine, {EngineEventType::CommandMode});
    REQUIRE(h.injector.injected.size() == 1);

    CHECK(CountStatusExact(h.sink.statuses, "busy during transcription, command mode ignored") == 1);

    // Drain the stale command-mode event: nothing began.
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(selection.capture_count == 0);
    CHECK(command_llm.call_count == 0);
    CHECK(h.capture.start_count == 1);
    CHECK(h.stt.transcribe_count == 1);
    CHECK_FALSE(engine->ProcessOne(0));

    // The command-mode hotkey posted while IDLE still works normally.
    h.stt.on_transcribe = nullptr;
    engine->PostEvent(EngineEventType::CommandMode);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::ARMED);
    CHECK(selection.capture_count == 1);

    // End the live command session cleanly.
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("paste last during transcription drains after the session and is harmless") {
    Harness h;
    auto engine = MakeEngine(h);
    // PasteLast is deliberately NOT marked as queued-while-busy: it touches
    // no session state (no FSM transition, no capture, no flags) and reads
    // last_text_, which by the time it drains holds the just-completed
    // transcript. A delayed paste re-injects the freshest text - exactly
    // what the user asked for - so dropping it would lose an action.
    DictatePostingDuringTranscription(h, *engine, {EngineEventType::PasteLast});
    REQUIRE(h.injector.injected.size() == 1);

    // No busy cue: this event is safe when delayed.
    CHECK_FALSE(HasStatus(h.sink.statuses, "busy"));

    // The queued paste drains after the session: one extra injection of
    // the just-completed transcript, session state untouched.
    engine->ProcessOne(0);
    REQUIRE(h.injector.injected.size() == 2);
    CHECK(h.injector.injected[1] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.stt.transcribe_count == 1);
    CHECK_FALSE(engine->ProcessOne(0));
}
