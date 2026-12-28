// Issue #48 (mic picker with live level meter) - engine-side pins.
//
// The daemon's SIGHUP reload of a changed mic_device routes through
// DictationEngine::SetMicDevice -> (at the next BeginCapture)
// IAudioCapture::SetDeviceName, so a user can switch mics without editing
// config.json by hand or restarting the daemon. These cases pin that wiring
// against FakeAudioCapture (whose SetDeviceName mirrors MiniaudioCapture:
// record the requested name, re-open through Reinitialize), plus the
// enumeration seam's light-build degrade.
//
// The TUI picker's list/selection logic is pinned in test_tui_model.cpp; the
// meter is MicPreview reuse (test_micpreview.cpp, issue #29).

#include "Fakes.h"

#include "EngineHarness.h"
#include "audio/CaptureDevices.h"

#include <doctest/doctest.h>
#include <string>

namespace {

using namespace lwf_test;

}  // namespace

TEST_CASE("the enumeration seam degrades to an empty list in the light test binary (#48)") {
    // lwf_tests never compiles with LWF_BUILD_FULL, so the seam returns the
    // honest empty list here - the shape the TUI model treats as "no
    // enumeration available, keep the free-text editor". (The FULL-build
    // miniaudio body lives in src/audio/CaptureDevices.cpp and is verified on
    // the CI full leg; this pin keeps the light contract from regressing into
    // a crash or a phantom device list.)
    const std::vector<std::string> devices = lwf::audio::EnumerateCaptureDevices();
    CHECK(devices.empty());
}

TEST_CASE("a pending mic_device switch applies before the next dictation (#48)") {
    Harness h;
    h.capture.reinit_result.store(true);
    auto engine = MakeEngine(h);

    // The daemon reload path: SetMicDevice only stores the request...
    engine->SetMicDevice("USB Desk Mic");
    CHECK(h.capture.set_device_count.load() == 0);

    // ...the next press applies it BEFORE Start(): the switch re-opened the
    // capture (SetDeviceName -> Reinitialize) and the session started on the
    // new device.
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);

    CHECK(h.capture.set_device_count.load() == 1);
    CHECK(h.capture.reinit_count.load() == 1);
    CHECK(h.capture.device_name == "USB Desk Mic");
    CHECK(h.capture.start_count.load() >= 1);
    CHECK(h.fsm.GetCurrentState() == State::ARMED);
    CHECK(h.sink.errors.empty());

    // And a clean session end: the switch broke nothing.
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    REQUIRE(h.injector.injected.size() == 1);
}

TEST_CASE("a mid-session mic switch defers to the next session (#48)") {
    Harness h;
    h.capture.reinit_result.store(true);
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::ARMED);

    // The switch lands while the session is capturing: it must NOT re-open
    // the device mid-capture (a live re-open would race the audio callback)...
    engine->SetMicDevice("Headset Mic");
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.set_device_count.load() == 0);
    CHECK(h.capture.reinit_count.load() == 0);
    CHECK(h.capture.start_count.load() == 1);  // the whole session on one device

    // ...the NEXT session opens on the new device instead.
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    CHECK(h.capture.set_device_count.load() == 1);
    CHECK(h.capture.reinit_count.load() == 1);
    CHECK(h.capture.device_name == "Headset Mic");
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("a switch to the session default (empty name) is a real switch (#48)") {
    Harness h;
    h.capture.reinit_result.store(true);
    auto engine = MakeEngine(h);

    engine->SetMicDevice("");
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);

    // "" is the system default request, not "no request" - the capture is
    // re-opened and records the empty selection, matching mic_device unset.
    CHECK(h.capture.set_device_count.load() == 1);
    CHECK(h.capture.device_name.empty());
    CHECK(h.capture.start_count.load() >= 1);
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("a capture that cannot switch keeps dictating on its device (#48)") {
    Harness h;
    // reinit_result false -> FakeAudioCapture::SetDeviceName records the
    // request but reports the re-open as failed (the light build's null
    // capture shape: IAudioCapture's default returns false without any
    // switch at all).
    h.capture.reinit_result.store(false);
    auto engine = MakeEngine(h);

    engine->SetMicDevice("Not A Device");
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);

    // The switch was attempted and reported unapplied - but the session
    // itself must still start and capture on the current device (the engine
    // treats the failed switch as a warning, never a session error).
    CHECK(h.capture.set_device_count.load() == 1);
    CHECK(h.capture.device_name == "Not A Device");  // recorded, re-open refused
    CHECK(h.capture.start_count.load() >= 1);
    CHECK(h.sink.errors.empty());
    CHECK(h.fsm.GetCurrentState() == State::ARMED);
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("a failed switch does not leak into later presses (#48)") {
    Harness h;
    h.capture.reinit_result.store(false);
    auto engine = MakeEngine(h);

    engine->SetMicDevice("Broken");
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);
    REQUIRE(h.capture.set_device_count.load() == 1);

    // The pending switch was consumed by that press; later sessions run
    // without re-attempting it (no per-press retry storm).
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    CHECK(h.capture.set_device_count.load() == 1);
    CHECK(h.capture.start_count.load() >= 2);
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}
