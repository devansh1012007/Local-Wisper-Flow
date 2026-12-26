#include "Fakes.h"

#include "EngineHarness.h"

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
    FinishReleaseHangover(h, *engine);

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
        // Issue #25: end the session through the tail window like production
        // (the worker's Tick fires it once the clock passes the deadline).
        FinishReleaseHangover(h, *engine);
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
        FinishReleaseHangover(h, *engine);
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
// Issue #25: the release-tail hangover
// ---------------------------------------------------------------------------

TEST_CASE("release hangover default matches the schema row") {
    // EngineTypes must stay in lockstep with the SettingsStore row
    // (release_hangover_ms, Int, default 200, range 0-500) - the pinned
    // schema shape lives in tests/test_settings.cpp.
    EngineSettings settings;
    CHECK(settings.release_hangover_ms == 200);
}

TEST_CASE("release keeps capturing through the hangover window and transcribes the tail") {
    Harness h;
    h.settings.release_hangover_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    REQUIRE(h.fsm.GetCurrentState() == State::CAPTURING);

    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    // The mic stays hot: the release armed a tail window instead of stopping.
    CHECK(h.capture.capturing.load() == true);
    CHECK(h.capture.stop_count.load() == 0);
    CHECK(h.stt.transcribe_count == 0);

    // Frames delivered inside the window land in the recording.
    h.Speak(2);  // +160 ms, still before the 200 ms deadline
    CHECK(h.capture.capturing.load() == true);

    // Past the deadline the session ends - and the tail was transcribed.
    h.clock.Advance(100);
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.capture.stop_count.load() == 1);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.stt.transcribe_count == 1);
    // Speech + tail: all 6 chunks reached the provider.
    CHECK(h.stt.last_pcm_samples.load() == 6 * kChunkSamples);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("release with a zero hangover stops the capture immediately") {
    Harness h;
    h.settings.release_hangover_ms = 0;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    // Back-compat: hangover disabled - the release itself stops + transcribes.
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.capture.stop_count.load() == 1);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.stt.transcribe_count == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("cancel during the hangover discards immediately without waiting") {
    Harness h;
    h.settings.release_hangover_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    REQUIRE(h.capture.capturing.load() == true);  // inside the tail window

    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);

    CHECK(h.capture.capturing.load() == false);  // the existing cancel path
    CHECK(h.stt.transcribe_count == 0);         // nothing transcribed
    CHECK(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "cancelled"));

    // The stale deadline must not resurrect the discarded session.
    h.clock.Advance(300);
    engine->ProcessOne(0);
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("release on a lost mic skips the hangover and stops immediately") {
    Harness h;
    h.settings.release_hangover_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    // The mic dies (unplug mid-utterance) before the key is released.
    h.capture.device_lost.store(true);

    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    // A dead mic has no tail worth keeping: the release stops + transcribes
    // at once (the pre-fix immediate shape) instead of arming a window that
    // no device can fill.
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.capture.stop_count.load() == 1);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.stt.transcribe_count == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("mic lost during the armed hangover discards without waiting out the tail") {
    Harness h;
    h.settings.release_hangover_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    REQUIRE(h.capture.capturing.load() == true);  // inside the tail window

    // The mic dies inside the window: Tick()'s DeviceLost poll (which stays
    // ahead of the hangover branch) ends the session through the mic-lost
    // path, and the retired deadline must not resurrect it afterwards.
    h.capture.device_lost.store(true);
    engine->ProcessOne(0);

    CHECK(h.capture.capturing.load() == false);
    CHECK(h.stt.transcribe_count == 0);  // discarded, not transcribed
    CHECK(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "dictation discarded: microphone lost"));

    h.clock.Advance(300);
    engine->ProcessOne(0);
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}
