#include "Fakes.h"

#include "EngineHarness.h"

#include "core/CommandModeController.h"
#include "core/DictationEngine.h"
#include "core/IToneFeedback.h"
#include "core/ToneGenerator.h"

#include <doctest/doctest.h>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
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

// Issue #19 coverage needs a selection-capable command controller; the fake
// mirrors tests/test_command.cpp's FakeSelectionCapture (kept local so the
// shared Fakes.h stays engine-only).
class GateSelectionCapture final : public ISelectionCapture {
public:
    std::optional<std::string> selection = std::string("the selected sentence goes here");
    int capture_count = 0;

    std::optional<std::string> CaptureSelection() override {
        ++capture_count;
        return selection;
    }

    void RestoreClipboard() override {}
};
// IB-33 (#33): the captured start-tone window in samples - the StartTone
// spec's duration at the harness capture's 16 kHz rate. The engine masks
// this many samples from the head of the session audio (and from VAD
// scoring) whenever the start tone actually played.
const std::size_t kStartToneWindowSamples =
    static_cast<std::size_t>(ToneGenerator::StartTone().duration_ms) * 16000 / 1000;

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

TEST_CASE("clipboard-only injection is not counted as delivered") {
    Harness h;
    h.injector.outcome = InjectionOutcome::ClipboardOnly;
    auto engine = MakeEngine(h);

    PressAndSpeak(h, *engine);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.sink.injected_count == 0);
    CHECK(h.sink.copied_count == 1);
    CHECK(HasStatus(h.sink.statuses, "copied to clipboard; manual paste required"));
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
    CHECK(h.sink.injected_count == 1);
    CHECK(h.sink.copied_count == 0);
}

TEST_CASE("paste-last uses clipboard-only outcome without counting delivery") {
    Harness h;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    REQUIRE(h.sink.injected_count == 1);

    h.injector.outcome = InjectionOutcome::ClipboardOnly;
    engine->PostEvent(EngineEventType::PasteLast);
    engine->ProcessOne(0);

    CHECK(h.sink.injected_count == 1);
    CHECK(h.sink.copied_count == 1);
    CHECK(HasStatus(h.sink.statuses, "last transcript copied; manual paste required"));
}

TEST_CASE("dictation history timestamps use wall time while durations use monotonic time") {
    Harness h;
    auto engine = MakeEngine(h);
    const std::int64_t before = h.clock.NowEpochSeconds();

    PressAndSpeak(h, *engine);

    REQUIRE(h.sink.results.size() == 1);
    const HistoryEntry& entry = h.sink.results.front();
    CHECK(entry.timestamp >= before);
    CHECK(entry.timestamp <= h.clock.NowEpochSeconds());
    CHECK(entry.timestamp > 1'700'000'000);
    CHECK(entry.timestamp != h.clock.NowMs());
    CHECK(entry.duration_ms >= 320);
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

TEST_CASE("armed release with quiet audio transcribes despite vad never firing") {
    // #32/#140: a quiet voice or weak mic that never crosses VAD may still
    // be rescued, but only with calibrated RMS energy sustained for 200 ms.
    // Quiet-speech boost runs after this gate, so it cannot rescue silence.
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Quiet(8, kQuietSpeechRmsFloor * 1.25f);  // 256 ms qualifying audio at 16 kHz
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.stt.transcribe_count == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "no vad speech; transcribing audio anyway"));
}

TEST_CASE("VAD-negative room noise below the calibrated RMS floor is not transcribed") {
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    // Sustained low-level room tone exceeds the historical 0.002 peak floor,
    // but not the calibrated RMS threshold.
    h.Quiet(12, kQuietSpeechRmsFloor * 0.75f);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "no speech detected"));
}

TEST_CASE("one loud transient cannot satisfy the sustained quiet-speech fallback") {
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    const std::vector<float> click(kChunkSamples, 0.20f);
    const std::vector<float> silence(kChunkSamples, 0.0f);
    h.clock.Advance(80);
    h.capture.Append(click);
    for (int i = 0; i < 8; ++i) {
        h.clock.Advance(80);
        h.capture.Append(silence);
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "no speech detected"));
}

TEST_CASE("armed release with below-floor audio still discards as no speech") {
    // #32/#140: a buffer that never reaches the calibrated RMS floor is
    // silence for the rescue path and keeps the existing discard.
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Quiet(4, kVadAmplitudeFloor * 0.75f);  // same hold, below the floor
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "no speech detected"));
    CHECK(!HasStatus(h.sink.statuses, "transcribing audio anyway"));
}

TEST_CASE("short tap with quiet audio is still discarded as a short tap") {
    // #32: energy above the floor does not bypass the minimum hold gate -
    // a 160 ms hold stays a tap even with quiet audio in the buffer.
    Harness h;
    h.settings.min_hold_ms = 250;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Quiet(2);  // 2 x 80 ms = 160 ms hold, energy above the floor
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "tap shorter than the minimum hold time"));
    CHECK(!HasStatus(h.sink.statuses, "transcribing audio anyway"));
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
    // Issue #31: the ARMED->CAPTURING transition that used to ride the audio
    // callback (instant with Append) now rides the engine's drain cadence
    // (the worker's <=20 ms turn in production) - the deterministic drive
    // needs one engine turn here to reach the drain before the assertion.
    engine->ProcessOne(0);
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

TEST_CASE("no-VAD double tap during release hangover converts the session to hands-free") {
    Harness h;
    h.settings.release_hangover_ms = 200;
    auto engine = std::make_unique<DictationEngine>(
        h.capture, nullptr, h.stt, h.pipeline, h.injector, h.fsm, h.clock, h.sink, h.settings);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();  // null-VAD path enters CAPTURING as soon as audio is drained
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::CAPTURING);
    REQUIRE(h.capture.capturing.load());
    CHECK_FALSE(engine->HandsFree());
    CHECK(h.stt.transcribe_count == 0);

    h.clock.Advance(100);  // the second tap lands inside the 200 ms tail
    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);
    CHECK(h.capture.capturing.load());
    CHECK(engine->HandsFree());
    CHECK(h.stt.transcribe_count == 0);

    // Passing the first release's old deadline must not end the converted
    // hands-free session. A second Toggle remains the explicit stop action.
    h.clock.Advance(150);
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load());
    CHECK(engine->HandsFree());

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK_FALSE(engine->HandsFree());
    CHECK(h.stt.transcribe_count == 1);
    REQUIRE(h.injector.injected.size() == 1);
}

TEST_CASE("PTT re-press during release hangover resumes the same capture") {
    Harness h;
    h.settings.release_hangover_ms = 200;
    auto engine = std::make_unique<DictationEngine>(
        h.capture, nullptr, h.stt, h.pipeline, h.injector, h.fsm, h.clock, h.sink, h.settings);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    REQUIRE(h.capture.capturing.load());

    h.clock.Advance(100);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load());
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);
    CHECK(h.stt.transcribe_count == 0);

    h.Speak(1);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load());

    h.clock.Advance(201);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.stt.transcribe_count == 1);
    REQUIRE(h.injector.injected.size() == 1);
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

TEST_CASE("mic lost during the armed hangover keeps the partial and skips the tail") {
    // Issue #25 armed the release tail; #26 (merged) makes the mic-lost path
    // KEEP the already-recorded audio and transcribe the partial through the
    // normal stop-and-transcribe path. Inside the hangover the loss ends the
    // session at once (no device left to wait out the window), the partial
    // is delivered, the MicLost error is emitted, and the retired deadline
    // cannot resurrect the finished session.
    Harness h;
    h.settings.release_hangover_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    REQUIRE(h.capture.capturing.load() == true);  // inside the tail window

    h.capture.device_lost.store(true);
    engine->ProcessOne(0);

    CHECK(h.capture.capturing.load() == false);  // ended at once, no tail wait
    CHECK(h.stt.transcribe_count == 1);          // the partial was kept (#26)
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    REQUIRE(h.sink.errors.size() == 1);
    CHECK(h.sink.errors[0] == ErrorCode::MicLost);

    // The stale deadline must not resurrect the finished session.
    h.clock.Advance(300);
    engine->ProcessOne(0);
    CHECK(h.stt.transcribe_count == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}


TEST_CASE("null-vad amplitude floor stays pinned at the historical value") {
    // #22: this floor applies to null-VAD window scoring only. The
    // VAD-negative release rescue uses its own calibrated RMS + duration
    // criteria (#140), so changing one cannot silently change the other.
    CHECK(kVadAmplitudeFloor == 0.002f);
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
    // Issue #31: the drain point - the speech windows must be scored (and
    // last_speech_ms_ stamped) while the fake clock still reads capture
    // time, like the <=20 ms worker cadence does in production; only then
    // can the 250 ms silence below elapse past the auto-stop deadline.
    engine->ProcessOne(0);
    h.clock.Advance(250);
    engine->ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("second toggle while capturing stops and transcribes (issue #28)") {
    // The --trigger toggle path must post Toggle, never emulate a
    // push-to-talk pair: a second toggle while speech is being captured is
    // the hands-free manual stop, so it stops and transcribes - a discard
    // here would lose spoken audio.
    Harness h;
    h.settings.hands_free_silence_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::ARMED);
    h.Speak();
    // Issue #31: the drain point (see the hangover twin above) - one engine
    // turn reaches the drain before the mid-session assertion, standing in
    // for the worker's <=20 ms drain cadence.
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::CAPTURING);

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.stt.transcribe_count == 1);
    CHECK(HasStatus(h.sink.statuses, "injected"));
    CHECK_FALSE(HasStatus(h.sink.statuses, "discarded"));
}

TEST_CASE("second toggle before speech ends the hands-free session honestly") {
    // Issue #28's pre-speech stop: while still ARMED (VAD has seen no
    // speech), a second toggle ends the session - the mic stops, hands-free
    // clears, and the discard says why instead of looking like a failed
    // push-to-talk release.
    Harness h;
    h.settings.hands_free_silence_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::ARMED);

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 0);
    CHECK(HasStatus(h.sink.statuses, "hands-free stopped before speech"));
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

TEST_CASE("mic start failure during hands-free clears the flag and frees the next session") {
    // Issue #44: a toggle arms a hands-free session, but when BeginCapture's
    // capture start threw, the MicUnavailable catch left the flag set - the
    // NEXT push-to-talk session was then auto-ended by the silence timer.
    Harness h;
    h.settings.hands_free_silence_ms = 200;
    auto engine = MakeEngine(h);

    h.capture.fail_start.store(true);
    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count.load() == 1);  // the start was attempted
    REQUIRE(h.sink.errors.size() == 1);
    CHECK(h.sink.errors[0] == ErrorCode::MicUnavailable);
    CHECK(!engine->HandsFree());  // the flag must not outlive the failed session

    // The mic recovers: the next push-to-talk session must run past a silence
    // longer than hands_free_silence_ms without being auto-stopped.
    h.capture.fail_start.store(false);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    h.clock.Advance(250);  // past hands_free_silence_ms
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);  // stale flag would auto-stop

    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    // Issue #25 interplay: drain the release tail before asserting.
    FinishReleaseHangover(h, *engine);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("hands-free flag stays live during a session and clears on silence auto-stop") {
    // Regression pin for the #44 fix: clearing the flag on the failure path
    // must not touch the untouched behavior - a real hands-free session still
    // auto-stops on silence and finishes the dictation.
    Harness h;
    h.settings.hands_free_silence_ms = 200;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::ARMED);
    CHECK(engine->HandsFree());  // live for the session in progress

    h.Speak();
    // Issue #31: the drain point - the speech that will anchor the silence
    // deadline must be scored while the clock still reads capture time
    // (production: the worker drains within <=20 ms of arrival).
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);
    h.clock.Advance(250);  // past hands_free_silence_ms
    engine->ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(!engine->HandsFree());  // cleared by the auto-stop exit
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
    // Issue #31: the capture-side recording this pin used to read is gone -
    // the engine worker owns the session audio now. The no-leak equivalent
    // is the transport ring fully drained after the last session (the drain
    // runs on every engine turn, so nothing can sit behind it) plus the
    // start-counter discipline above staying flat.
    CHECK(h.capture.RingSize() == 0);
    CHECK(h.capture.DroppedAudioFrames() == 0);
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
    // Issue #31: the drain point (see the hands-free twins above) - the
    // speech anchor is scored while the clock still reads capture time.
    engine->ProcessOne(0);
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

TEST_CASE("begin capture resets the vad once per session") {
    // issue #21: a recurrent VAD (Silero) must not carry state across
    // utterances - BeginCapture() resets the provider at every session
    // start, so two consecutive sessions reset exactly twice (once each,
    // never zero, never more).
    Harness h;
    auto engine = MakeEngine(h);

    PressAndSpeak(h, *engine);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.vad.reset_count() == 1);

    PressAndSpeak(h, *engine);
    REQUIRE(h.injector.injected.size() == 2);
    CHECK(h.vad.reset_count() == 2);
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
    // The accurate-delivery rework (issue #104): the default Injected
    // outcome path reports through OnDictationInjected + the outcome-named
    // status ("last transcript delivered"), not the old blanket string.
    CHECK(HasStatus(h.sink.statuses, "last transcript delivered"));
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

// Issue #19: the paused-dictation gate. dictation_enabled lives in the
// engine's settings snapshot and the engine itself is the single gate
// authority - press/toggle/command/paste events are dropped inside
// HandleEvent while paused, release and cancel always pass through, and a
// pause landing mid-session cancels it like the cancel hotkey.

TEST_CASE("dictation disabled ignores the ptt press hotkey") {
    Harness h;
    h.settings.dictation_enabled = false;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count == 0);  // mic never opened
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.injector.injected.empty());
}

TEST_CASE("a press queued before the pause never starts capture") {
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);   // queued while still enabled
    engine->SetDictationEnabled(false);            // pause lands first
    engine->ProcessOne(0);                          // press gated after the pause

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count == 0);
    CHECK(h.injector.injected.empty());
}

TEST_CASE("dictation disabled ignores the toggle hotkey") {
    Harness h;
    h.settings.dictation_enabled = false;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::Toggle);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.start_count == 0);  // hands-free never armed the mic
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.injector.injected.empty());
}

TEST_CASE("dictation disabled ignores command mode and never arms a selection") {
    Harness h;
    h.settings.dictation_enabled = false;
    auto engine = MakeEngine(h);
    GateSelectionCapture selection;
    ScriptedLlm command_llm;
    CommandModeController controller(selection, &command_llm, h.injector);
    engine->SetCommandController(&controller);

    engine->PostEvent(EngineEventType::CommandMode);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(selection.capture_count == 0);  // no clipboard grab while paused
    CHECK(h.capture.start_count == 0);
    CHECK(command_llm.call_count == 0);
}

TEST_CASE("dictation disabled ignores paste last") {
    Harness h;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    REQUIRE(h.injector.injected.size() == 1);

    engine->SetDictationEnabled(false);
    engine->PostEvent(EngineEventType::PasteLast);
    engine->ProcessOne(0);  // pause-cancel (no-op while idle)
    engine->ProcessOne(0);  // paste-last dropped by the gate
    CHECK(h.injector.injected.size() == 1);
}

TEST_CASE("pausing dictation mid-capture cancels the active session") {
    Harness h;
    auto engine = MakeEngine(h);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    // Issue #31: the drain point - one engine turn stands in for the
    // worker's <=20 ms drain cadence before the mid-session assertion.
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::CAPTURING);

    engine->SetDictationEnabled(false);  // badge flips to Paused mid-recording
    engine->ProcessOne(0);               // drains the pause-cancel

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.capturing.load() == false);  // mic stopped at once
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.injector.injected.empty());
    CHECK(HasStatus(h.sink.statuses, "cancelled"));
}

TEST_CASE("set settings with dictation disabled cancels the active session") {
    // The Windows ApplySettings path pauses through SetSettings, not through
    // SetDictationEnabled; both must carry the pause-cancel.
    Harness h;
    auto engine = MakeEngine(h);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    // Issue #31: the drain point - one engine turn stands in for the
    // worker's <=20 ms drain cadence before the mid-session assertion.
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::CAPTURING);

    EngineSettings paused = h.settings;
    paused.dictation_enabled = false;
    engine->SetSettings(paused);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.injector.injected.empty());
    CHECK(HasStatus(h.sink.statuses, "cancelled"));
}

TEST_CASE("a release posted while paused passes the gate and is consumed") {
    Harness h;
    auto engine = MakeEngine(h);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    // Issue #31: the drain point - one engine turn stands in for the
    // worker's <=20 ms drain cadence before the mid-session assertion.
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::CAPTURING);

    engine->SetDictationEnabled(false);             // pause posts the cancel
    engine->PostEvent(EngineEventType::PttRelease);  // release while paused

    CHECK(engine->ProcessOne(0));  // pause-cancel ends the session
    CHECK(engine->ProcessOne(0));  // release consumed, not dropped by the gate
    CHECK_FALSE(engine->ProcessOne(0));  // queue fully drained

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.injector.injected.empty());
}

TEST_CASE("a pause landing before the release discards the transcription") {
    Harness h;
    auto engine = MakeEngine(h);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);  // queued, not yet processed
    engine->SetDictationEnabled(false);              // pause wins the race

    engine->ProcessOne(0);  // release runs: with #25 it arms the release tail
    engine->ProcessOne(0);  // the pause-cancel discards the session in flight
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.injector.injected.empty());
    CHECK(HasStatus(h.sink.statuses, "cancelled"));

    engine->ProcessOne(0);  // any remaining pause-cancel (a no-op on idle now)
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.injector.injected.empty());
}

TEST_CASE("re-enabling dictation restores the capture flow") {
    Harness h;
    auto engine = MakeEngine(h);

    engine->SetDictationEnabled(false);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);  // pause-cancel (no-op while idle)
    engine->ProcessOne(0);  // press gated
    CHECK(h.capture.start_count == 0);

    engine->SetDictationEnabled(true);
    PressAndSpeak(h, *engine);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("a repeated pause posts only one cancel") {
    // Only the enabled->disabled edge acts; re-running the paused snapshot
    // (SetSettings with dictation_enabled=false) or repeating the switch must
    // not stack extra Cancel events on the queue.
    Harness h;
    auto engine = MakeEngine(h);

    engine->SetDictationEnabled(false);  // the edge: one pause-cancel
    EngineSettings still_paused = h.settings;
    still_paused.dictation_enabled = false;
    engine->SetSettings(still_paused);  // false -> false: no edge
    engine->SetDictationEnabled(false);  // already paused: no edge

    CHECK(engine->ProcessOne(0));  // exactly the one pause-cancel
    CHECK_FALSE(engine->ProcessOne(0));  // queue drained - no duplicate cancels
}

TEST_CASE("pausing while armed cancels the pending session") {
    // The press went through while enabled but no speech started yet; the
    // pause must still close the mic immediately instead of letting the
    // armed session run to max_recording_ms.
    Harness h;
    auto engine = MakeEngine(h);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::ARMED);
    REQUIRE(h.capture.capturing.load() == true);

    engine->SetDictationEnabled(false);
    engine->ProcessOne(0);  // pause-cancel

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.injector.injected.empty());
    CHECK(HasStatus(h.sink.statuses, "cancelled"));
}

TEST_CASE("a pause landing mid-transcription discards the result") {
    // The pause flips cancel_requested_ the moment it is posted (W01-1), so a
    // transcription already in flight is discarded at the post-work checkpoint
    // even though the stt call itself runs to completion.
    Harness h;
    auto engine = MakeEngine(h);
    h.stt.on_transcribe = [&] { engine->SetDictationEnabled(false); };

    PressAndSpeak(h, *engine);

    CHECK(h.stt.transcribe_count == 1);  // the call itself completed
    CHECK(h.injector.injected.empty());  // ...but its result was discarded
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "cancelled during transcription"));
}

// IB-33 (#33): the start tone plays while the capture is already open, so
// the beep lands at the head of the recorded session audio and must be
// masked out of everything the engine hands to STT (and out of VAD input).
TEST_CASE("start tone window is trimmed from the head of the audio handed to stt") {
    Harness h;
    h.settings.sound_enabled = true;
    auto engine = MakeEngine(h);
    RecordingTones tones;
    engine->SetToneFeedback(&tones);

    // Four chunks with distinct values pin exactly WHICH samples were
    // dropped (a wrong trim of a full chunk would land on a different value).
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    for (int i = 0; i < 4; ++i) {
        h.clock.Advance(80);
        h.capture.Append(std::vector<float>(kChunkSamples, 0.1f * static_cast<float>(i + 1)));
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    // Issue #25 interplay: the stop tone + STT call land after the tail.
    FinishReleaseHangover(h, *engine);

    // The tone actually played (start + stop) - only then is the window masked.
    REQUIRE(tones.specs.size() == 2);
    CHECK(tones.specs[0].duration_ms == ToneGenerator::StartTone().duration_ms);

    REQUIRE(h.stt.received_pcm.size() == 1);
    const std::vector<float>& pcm = h.stt.received_pcm[0];
    // 4 x 512 recorded with the 960-sample tone window dropped from the head.
    REQUIRE(pcm.size() == 4 * kChunkSamples - kStartToneWindowSamples);
    // Sample 960 lands inside chunk 1 (value 0.2): the head was trimmed
    // mid-chunk, not at a chunk boundary. The trimmed pcm keeps the last 64
    // chunk-1 samples, then chunk 2 (0.3) and chunk 3 (0.4).
    CHECK(pcm.front() == doctest::Approx(0.2f));
    CHECK(pcm[2 * kChunkSamples - kStartToneWindowSamples - 1] == doctest::Approx(0.2f));
    CHECK(pcm[2 * kChunkSamples - kStartToneWindowSamples] == doctest::Approx(0.3f));
    CHECK(pcm.back() == doctest::Approx(0.4f));
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
}

// IB-33 (#33): no tone played - no trim. Sound disabled means BeginCapture
// never plays the start tone, so the full recording reaches STT.
TEST_CASE("no tone window is trimmed when sound is disabled") {
    Harness h;
    h.settings.sound_enabled = false;
    auto engine = MakeEngine(h);
    RecordingTones tones;
    engine->SetToneFeedback(&tones);

    PressAndSpeak(h, *engine);

    CHECK(tones.specs.empty());
    REQUIRE(h.stt.received_pcm.size() == 1);
    CHECK(h.stt.received_pcm[0].size() == 4 * kChunkSamples);
}

// IB-33 (#33): sound enabled but no tone feedback attached - PlayTone() is a
// no-op, no beep can be in the recording, and trimming would eat the user's
// first real samples instead.
TEST_CASE("no tone window is trimmed when no tone feedback is attached") {
    Harness h;  // sound_enabled defaults to true
    auto engine = MakeEngine(h);  // no SetToneFeedback: tones_ == nullptr

    PressAndSpeak(h, *engine);

    REQUIRE(h.stt.received_pcm.size() == 1);
    CHECK(h.stt.received_pcm[0].size() == 4 * kChunkSamples);
}

// IB-33 (#33): a session that ends inside the tone window clamps the trim to
// the buffer length - STT gets an empty buffer and behaves like today. No
// VAD, so the masked head cannot keep the session ARMED on its way to the
// transcription path.
TEST_CASE("tone window trim is clamped when the recording is shorter than the tone") {
    Harness h;
    h.settings.sound_enabled = true;
    h.settings.min_hold_ms = 50;
    h.settings.min_tap_samples = 256;
    DictationEngine engine(h.capture, nullptr, h.stt, h.pipeline, h.injector,
                           h.fsm, h.clock, h.sink, h.settings);
    RecordingTones tones;
    engine.SetToneFeedback(&tones);

    engine.PostEvent(EngineEventType::PttPress);
    engine.ProcessOne(0);
    h.clock.Advance(80);
    h.capture.Append(std::vector<float>(kChunkSamples, 0.3f));  // 512 < 960
    engine.PostEvent(EngineEventType::PttRelease);
    engine.ProcessOne(0);
    // Issue #25 interplay: the stop tone + STT call land after the tail.
    FinishReleaseHangover(h, engine);

    REQUIRE(tones.specs.size() == 2);
    REQUIRE(h.stt.received_pcm.size() == 1);
    CHECK(h.stt.received_pcm[0].empty());  // the clamp consumed the buffer
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

// IB-33 (#33): the too-short discard gate keeps running on the RAW recording
// (not the trimmed one) - a tone-enabled session shorter than
// min_tap_samples is discarded exactly as before.
TEST_CASE("too-short discard is unchanged with the tone enabled") {
    Harness h;
    h.settings.sound_enabled = true;
    h.settings.min_hold_ms = 50;
    DictationEngine engine(h.capture, nullptr, h.stt, h.pipeline, h.injector,
                           h.fsm, h.clock, h.sink, h.settings);
    RecordingTones tones;
    engine.SetToneFeedback(&tones);

    engine.PostEvent(EngineEventType::PttPress);
    engine.ProcessOne(0);
    h.clock.Advance(80);
    h.capture.Append(std::vector<float>(kChunkSamples, 0.3f));  // 512 < 1600
    engine.PostEvent(EngineEventType::PttRelease);
    engine.ProcessOne(0);
    // Issue #25 interplay: the too-short discard fires after the tail.
    FinishReleaseHangover(h, engine);

    CHECK(HasStatus(h.sink.statuses, "tap ignored: recording too short"));
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

// IB-33 (#33): the tone window is dropped BEFORE VAD scoring, so the beep
// cannot trip onset detection. Two chunks (1024 samples) leave only 64
// samples past the 960-sample window - too few to fill a 512-sample VAD
// window, so the session must still be ARMED (pre-fix it was CAPTURING
// after the very first chunk, the beep scoring as speech).
TEST_CASE("tone window is excluded from vad onset detection") {
    Harness h;
    h.settings.sound_enabled = true;
    auto engine = MakeEngine(h);
    RecordingTones tones;
    engine->SetToneFeedback(&tones);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    h.capture.Append(std::vector<float>(kChunkSamples, 0.3f));
    h.capture.Append(std::vector<float>(kChunkSamples, 0.3f));
    // Issue #31: the drain point - the chunks sit in the transport ring
    // until an engine turn drains them; one turn here (the deterministic
    // stand-in for the worker's <=20 ms cadence) makes the ARMED check
    // below a real scored-and-masked observation instead of a vacuous one.
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::ARMED);
    // A third chunk completes the first post-window VAD window: onset fires.
    h.capture.Append(std::vector<float>(kChunkSamples, 0.3f));
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    // Issue #25 interplay: the session completes after the release tail.
    FinishReleaseHangover(h, *engine);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);

    // Contrast: with sound disabled nothing is masked and the same first
    // chunk is scored (and trips onset) immediately.
    Harness h2;
    h2.settings.sound_enabled = false;
    auto engine2 = MakeEngine(h2);
    engine2->PostEvent(EngineEventType::PttPress);
    engine2->ProcessOne(0);
    h2.vad.SetSpeech(true);
    h2.capture.Append(std::vector<float>(kChunkSamples, 0.3f));
    // Issue #31: the drain point (see the masked twin above).
    engine2->ProcessOne(0);
    CHECK(h2.fsm.GetCurrentState() == State::CAPTURING);
    engine2->PostEvent(EngineEventType::PttRelease);
    engine2->ProcessOne(0);
}

// ---------------------------------------------------------------------------
// Issue #27: a hotkey press during transcription loses the next dictation
// ---------------------------------------------------------------------------

TEST_CASE("press during transcription gets exactly one audible busy cue and starts no session") {
    Harness h;
    auto engine = MakeEngine(h);
    RecordingTones tones;
    engine->SetToneFeedback(&tones);

    // The production press shape: the hotkey poller calls PostEvent while
    // the worker is still inside StopAndTranscribe. The fake STT posts the
    // press from inside Transcribe - the same in-busy shape the cancel
    // tests use.
    DictatePostingDuringTranscription(h, *engine, {EngineEventType::PttPress});
    REQUIRE(h.injector.injected.size() == 1);

    // The textual status is emitted at post time and the distinct busy tone
    // is enqueued immediately as well (Start/Stop tones are separate presets).
    CHECK(CountStatusExact(h.sink.statuses, "busy during transcription, press ignored") == 1);
    int busy_tones = 0;
    for (const ToneGenerator::ToneSpec& spec : tones.specs) {
        if (spec.frequency_hz == ToneGenerator::BusyTone().frequency_hz &&
            spec.duration_ms == ToneGenerator::BusyTone().duration_ms) {
            ++busy_tones;
        }
    }
    CHECK(busy_tones == 1);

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

namespace {

class CancellableBlockingStt final : public IInferenceProvider {
public:
    std::string Transcribe(const std::vector<float>&) override {
        std::unique_lock<std::mutex> lock(mutex_);
        started_ = true;
        cv_.notify_all();
        const bool cancelled = cv_.wait_for(lock, std::chrono::seconds(10),
                                            [this] { return cancel_requested_; });
        returned_on_cancel_ = cancelled;
        return cancelled ? std::string{} : std::string("should not inject");
    }

    std::string ProcessText(const std::string& text, const std::string&) override { return text; }

    void RequestCancel() override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cancel_requested_ = true;
        }
        cv_.notify_all();
    }

    bool WaitUntilStarted(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, timeout, [this] { return started_; });
    }

    bool CancelRequested() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return cancel_requested_;
    }

    bool ReturnedOnCancel() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return returned_on_cancel_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool started_ = false;
    bool cancel_requested_ = false;
    bool returned_on_cancel_ = false;
};

}  // namespace

TEST_CASE("IB-103: Stop cancels an in-flight transcription and returns promptly") {
    Harness h;
    h.settings.release_hangover_ms = 0;
    CancellableBlockingStt stt;
    DictationCleanup cleanup(&h.llm);
    TextPipeline pipeline(cleanup);
    DictationEngine engine(h.capture, &h.vad, stt, pipeline, h.injector, h.fsm, h.clock, h.sink,
                           h.settings);

    engine.Start();
    engine.PostEvent(EngineEventType::PttPress);

    const auto arm_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (h.fsm.GetCurrentState() != State::ARMED &&
           std::chrono::steady_clock::now() < arm_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(h.fsm.GetCurrentState() == State::ARMED);

    h.Speak(4);
    const auto capture_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (h.fsm.GetCurrentState() != State::CAPTURING &&
           std::chrono::steady_clock::now() < capture_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(h.fsm.GetCurrentState() == State::CAPTURING);
    engine.PostEvent(EngineEventType::PttRelease);

    REQUIRE(stt.WaitUntilStarted(std::chrono::seconds(2)));

    const auto stop_start = std::chrono::steady_clock::now();
    engine.Stop();
    const auto stop_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - stop_start);

    CHECK(stt.CancelRequested());
    CHECK(stt.ReturnedOnCancel());
    CHECK(stop_elapsed < std::chrono::seconds(2));
    CHECK(h.injector.injected.empty());
}
