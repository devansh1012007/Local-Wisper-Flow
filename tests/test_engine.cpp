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

// IB-33 (#33): the captured start-tone window in samples - the StartTone
// spec's duration at the harness capture's 16 kHz rate. The engine masks
// this many samples from the head of the session audio (and from VAD
// scoring) whenever the start tone actually played.
const std::size_t kStartToneWindowSamples =
    static_cast<std::size_t>(ToneGenerator::StartTone().duration_ms) * 16000 / 1000;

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
    CHECK(h.fsm.GetCurrentState() == State::ARMED);
    // A third chunk completes the first post-window VAD window: onset fires.
    h.capture.Append(std::vector<float>(kChunkSamples, 0.3f));
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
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
    CHECK(h2.fsm.GetCurrentState() == State::CAPTURING);
    engine2->PostEvent(EngineEventType::PttRelease);
    engine2->ProcessOne(0);
}
