// Post-fix wave FB (engine wiring) regression pins, 2026-12-21.
//
// Covers the findings fixed in this cluster (see
// docs/agent-ops/20261221-postfix-review/fixes/FB.md for the map):
//   W01-1  cancel posted during the transcribe->inject window is honored
//   W01-2  command_timeout_ms reaches the command-mode LLM budget (clamped)
//   W01-3  min_hold_ms gates a CAPTURING release
//   W02-2/W03-3  dictionary_fuzzy reaches PersonalDictionary::Enforce
//   W02-5  quiet_speech_boost schema row restored
//   W03-1  hallucination-only transcripts take the empty/no-inject path
//   W03-4  debug_log_transcripts writes the transcript only when enabled
//   W03-6  preserve_sentinels knob reaches the cleanup prompt (atomic)
//   RV-FB N2 (rework)  cancel posted during the command LLM run discards
//          the edit and restores the clipboard
//
// Style follows tests/test_engine.cpp / test_command.cpp / test_log.cpp /
// test_settings.cpp: doctest, lwf_test fakes, deterministic ProcessOne
// drive (no started worker unless a case says otherwise).

#include "Fakes.h"
#include "test_env.h"
#include "EngineHarness.h"

#include "core/CommandModeController.h"
#include "core/DictationCleanup.h"
#include "core/DictationEngine.h"
#include "core/Log.h"
#include "core/PersonalDictionary.h"
#include "core/SettingsStore.h"
#include "core/SpokenCommandProcessor.h"
#include "core/TextPipeline.h"
#include "core/WhisperText.h"

#include <functional>

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace lwf_test;

std::string TempDir(const char* name) {
    // W09-3/RV-FT N3: pid-scoped via the shared helper (lwf-<pid>- prefix)
    // so concurrent lwf_tests runs cannot collide.
    const std::string dir = lwf_test::TempPath(std::string("lwf_fix_fb_dir_") + name);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

std::string ReadAll(const std::string& path) {
    std::ifstream file(path);
    std::ostringstream stream;
    stream << file.rdbuf();
    return stream.str();
}

int CountOccurrences(const std::string& haystack, const std::string& needle) {
    int count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

// Selection source for the engine's command-mode wiring (mirrors the
// main.cpp path: the engine arms selection capture on CommandMode).
class FakeSelectionCapture final : public ISelectionCapture {
public:
    std::optional<std::string> selection = std::string("the selected sentence goes here");
    int restore_count = 0;
    int capture_count = 0;

    std::optional<std::string> CaptureSelection() override {
        ++capture_count;
        return selection;
    }

    void RestoreClipboard() override { ++restore_count; }
};

// LLM that stalls past a small budget, for the command-mode timeout path
// (same shape as test_command.cpp's SlowLlm).
class StallLm final : public ILlmProvider {
public:
    std::atomic<int> calls{0};
    // RV-FB N2: fired inside Process() so a test can post an engine event
    // while the command LLM is mid-edit (the W01-1 shape, command path).
    std::function<void()> on_process;

    std::string Process(const std::string&, const std::string&) override {
        calls.fetch_add(1, std::memory_order_relaxed);
        if (on_process) {
            on_process();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        return "the edited sentence";
    }
};

// Drives one command-mode dictation through a ProcessOne-driven engine and
// returns it, so subcases can assert on the shared wiring pieces.
struct CommandHarness {
    FakeClock clock;
    FakeAudioCapture capture;
    ScriptedVad vad{false};
    FakeStt stt;
    PassthroughLlm pipeline_llm;
    DictationCleanup cleanup{&pipeline_llm};
    TextPipeline pipeline{cleanup};
    RecordingInjector injector;
    DictationFSM fsm;
    RecordingSink sink;
    FakeSelectionCapture selection;
    StallLm command_llm;
    std::unique_ptr<CommandModeController> controller;
    std::unique_ptr<DictationEngine> engine;

    explicit CommandHarness(EngineSettings settings) {
        stt.transcript = "make it formal";  // the spoken instruction
        controller = std::make_unique<CommandModeController>(selection, &command_llm, injector);
        engine = std::make_unique<DictationEngine>(capture, &vad, stt, pipeline, injector, fsm,
                                                   clock, sink, settings);
        engine->SetCommandController(controller.get());
    }

    void SpeakInstruction() {
        vad.SetSpeech(true);
        const std::vector<float> chunk(kChunkSamples, 0.3f);
        for (int i = 0; i < 4; ++i) {
            // W01-3: 4 x 80 ms = 320 ms > the default min_hold_ms (250).
            clock.Advance(80);
            capture.Append(chunk);
        }
    }

    void Run() {
        engine->PostEvent(EngineEventType::CommandMode);
        engine->ProcessOne(0);
        SpeakInstruction();
        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        // Issue #25: the release arms the default 200 ms tail window; push
        // the fake clock past it and run one more engine turn so the
        // command edit completes here (this harness keeps its own clock).
        clock.Advance(201);
        engine->ProcessOne(0);
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// W01-2: command_timeout_ms
// ---------------------------------------------------------------------------

TEST_CASE("command_timeout_ms default and clamp bounds") {
    // Default: the schema row is 8000 with range 500..60000 (SettingsStore
    // BuildSchema); the EngineSettings default must match it exactly.
    EngineSettings settings;
    CHECK(settings.command_timeout_ms == 8000);

    // Clamp at both schema boundaries (inclusive) and beyond.
    CHECK(ClampCommandTimeoutMs(0) == 500);
    CHECK(ClampCommandTimeoutMs(499) == 500);
    CHECK(ClampCommandTimeoutMs(500) == 500);
    CHECK(ClampCommandTimeoutMs(8000) == 8000);
    CHECK(ClampCommandTimeoutMs(60000) == 60000);
    CHECK(ClampCommandTimeoutMs(60001) == 60000);
    CHECK(ClampCommandTimeoutMs(2147483647) == 60000);
    CHECK(ClampCommandTimeoutMs(-1) == 500);
}

TEST_CASE("engine command mode uses the command_timeout_ms budget") {
    SUBCASE("default 8000 outlasts a 600 ms command LLM") {
        CommandHarness h{EngineSettings{}};
        h.Run();
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
        REQUIRE(h.injector.injected.size() == 1);
        CHECK(h.injector.injected[0] == "the edited sentence");
        CHECK(h.command_llm.calls.load() == 1);
        CHECK(HasStatus(h.sink.statuses, "command applied"));
    }
    SUBCASE("a 500 ms budget aborts the same stall") {
        // Pre-fix the budget was the hardcoded 8000: this stall succeeded.
        EngineSettings settings;
        settings.command_timeout_ms = 500;
        CommandHarness h{settings};
        h.Run();
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
        CHECK(h.injector.injected.empty());
        REQUIRE(h.sink.errors.size() == 1);
        CHECK(h.sink.errors[0] == ErrorCode::LlmTimeout);
        CHECK(h.command_llm.calls.load() == 1);
    }
    SUBCASE("an out-of-range budget clamps to 60000 instead of misbehaving") {
        EngineSettings settings;
        settings.command_timeout_ms = 1000000;
        CommandHarness h{settings};
        h.Run();
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
        REQUIRE(h.injector.injected.size() == 1);
        CHECK(h.injector.injected[0] == "the edited sentence");
    }
}

// ---------------------------------------------------------------------------
// RV-FB N2 (post-fix review rework): cancel during the command LLM run
// ---------------------------------------------------------------------------

TEST_CASE("a cancel posted during the command LLM run discards the edit") {
    // The command-mode sibling of the W01-1 transcription checkpoint: the
    // cancel is posted from INSIDE the stalled command LLM (the same shape
    // as h.stt.on_transcribe), so it lands while the worker is busy and
    // pre-fix queued behind it - the edit was applied anyway.
    CommandHarness h{EngineSettings{}};
    h.command_llm.on_process = [&]() {
        h.engine->PostEvent(EngineEventType::Cancel);
    };
    h.Run();

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.command_llm.calls.load() == 1);  // the LLM edit ran...
    CHECK(h.injector.injected.empty());      // ...but nothing was applied
    CHECK(HasStatus(h.sink.statuses, "cancelled during command"));
    CHECK(h.selection.restore_count >= 1);  // the user's clipboard is back
}

// ---------------------------------------------------------------------------
// W02-2 / W03-3: dictionary_fuzzy
// ---------------------------------------------------------------------------

TEST_CASE("dictionary_fuzzy reaches PersonalDictionary::Enforce") {
    PassthroughLlm llm;
    DictationCleanup cleanup(&llm);
    TextPipeline pipeline(cleanup);
    PersonalDictionary dict;
    dict.SetWords({"kubernetes"});
    pipeline.SetDictionary(&dict);

    // Two-argument form: the flag is the Enforce fuzzy argument.
    CHECK(pipeline.Process("the kubernets cluster", true) == "the kubernetes cluster");
    CHECK(pipeline.Process("the kubernets cluster", false) == "the kubernets cluster");
    // Single-argument form keeps the previous default (fuzzy on).
    CHECK(pipeline.Process("the kubernets cluster") == "the kubernetes cluster");
}

TEST_CASE("engine plumbs dictionary_fuzzy per dictation") {
    SUBCASE("default true keeps fuzzy rewrites") {
        Harness h;
        PersonalDictionary dict;
        dict.SetWords({"kubernetes"});
        h.pipeline.SetDictionary(&dict);
        h.stt.transcript = "the kubernets cluster";
        auto engine = MakeEngine(h);
        PressAndSpeak(h, *engine);
        REQUIRE(h.injector.injected.size() == 1);
        CHECK(h.injector.injected[0] == "the kubernetes cluster");
    }
    SUBCASE("false disables the fuzzy pass end to end") {
        Harness h;
        PersonalDictionary dict;
        dict.SetWords({"kubernetes"});
        h.pipeline.SetDictionary(&dict);
        h.stt.transcript = "the kubernets cluster";
        h.settings.dictionary_fuzzy = false;
        auto engine = MakeEngine(h);
        PressAndSpeak(h, *engine);
        REQUIRE(h.injector.injected.size() == 1);
        CHECK(h.injector.injected[0] == "the kubernets cluster");
    }
}

// ---------------------------------------------------------------------------
// W03-4: debug_log_transcripts
// ---------------------------------------------------------------------------

TEST_CASE("transcripts reach the log only when debug_log_transcripts is set") {
    const std::string dir = TempDir("transcript");
    lwf::Log::Init(dir);
    const bool prior_transcript_logging = lwf::Log::TranscriptLogging();
    lwf::Log::SetLevel(lwf::LogLevel::Debug);
    // Log's own opt-in is on for both engines below, so the only variable is
    // the engine-side flag - exactly the W03-4 gap.
    lwf::Log::SetTranscriptLogging(true);

    {
        Harness h;
        h.settings.debug_log_transcripts = true;
        auto engine = MakeEngine(h);
        PressAndSpeak(h, *engine);
        REQUIRE(h.injector.injected.size() == 1);
        REQUIRE(h.sink.results.size() == 1);
        // The logged text is the same text reported to the sink.
        CHECK(h.sink.results[0].text == "hello world");
        const std::string log = ReadAll(dir + "/lwf.log");
        CHECK(log.find("[TRANSCRIPT] hello world") != std::string::npos);
    }
    {
        // Default setting: the singleton is still opted in, but the engine
        // must not hand any transcript to Log.
        Harness h;
        auto engine = MakeEngine(h);
        PressAndSpeak(h, *engine);
        REQUIRE(h.injector.injected.size() == 1);
        const std::string log = ReadAll(dir + "/lwf.log");
        CHECK(CountOccurrences(log, "[TRANSCRIPT] hello world") == 1);
    }

    // R23-5 discipline (see test_log.cpp): Log is a process-wide singleton -
    // restore the flags observed on entry so later suites stay quiet.
    lwf::Log::SetTranscriptLogging(prior_transcript_logging);
    lwf::Log::SetLevel(lwf::LogLevel::Info);
}

// ---------------------------------------------------------------------------
// W01-1: cancel during the transcribe->inject window
// ---------------------------------------------------------------------------

TEST_CASE("a cancel posted during transcription suppresses the inject") {
    Harness h;
    auto engine = MakeEngine(h);
    // The production cancel shape: Escape / --trigger cancel funnels into
    // PostEvent(Cancel). Pre-fix the event was merely queued behind the busy
    // worker and the text was injected anyway; PostEvent now flips the
    // cancel-requested state immediately, so the post-transcribe checkpoint
    // in StopAndTranscribe drops the transcript.
    h.stt.on_transcribe = [&]() { engine->PostEvent(EngineEventType::Cancel); };

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    CHECK(h.stt.transcribe_count == 1);  // transcription had started...
    CHECK(h.injector.injected.empty());  // ...but nothing was injected
    CHECK(HasStatus(h.sink.statuses, "cancelled during transcription"));
    CHECK(h.fsm.GetCurrentState() == State::IDLE);

    // The stale queued Cancel must not kill the NEXT dictation: drain it (a
    // no-op at IDLE), then a fresh session works. Same-thread ProcessOne
    // drive, so clearing the fake's hook between sessions is race-free.
    engine->ProcessOne(0);
    h.stt.on_transcribe = nullptr;
    PressAndSpeak(h, *engine);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

// ---------------------------------------------------------------------------
// W01-3: min_hold_ms gates a CAPTURING release
// ---------------------------------------------------------------------------

TEST_CASE("min_hold_ms discards a speech-capturing release that is too short") {
    SUBCASE("a 120 ms hold that caught speech is discarded before transcription") {
        Harness h;
        auto engine = MakeEngine(h);
        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        h.vad.SetSpeech(true);
        const std::vector<float> chunk(kChunkSamples, 0.3f);
        for (int i = 0; i < 4; ++i) {
            h.clock.Advance(30);
            h.capture.Append(chunk);
        }
        // Issue #31: the drain point - the hold's speech must be scored
        // (and the hold's end clock read) at capture time, so one engine
        // turn stands in for the worker's <=20 ms drain cadence before the
        // mid-session assertion.
        engine->ProcessOne(0);
        REQUIRE(h.fsm.GetCurrentState() == State::CAPTURING);
        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        FinishReleaseHangover(h, *engine);

        // 4 x 512 = 2048 samples clears min_tap_samples (1600), so only the
        // min_hold gate can explain the discard.
        CHECK(h.stt.transcribe_count == 0);
        CHECK(h.injector.injected.empty());
        CHECK(HasStatus(h.sink.statuses, "tap ignored: shorter than min_hold_ms"));
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
    }
    SUBCASE("the default hangover tail must not satisfy the min_hold gate") {
        // Issue #25: the same 120 ms hold, but the release arms the default
        // 200 ms tail window and the mic stays hot - tail frames keep
        // landing in the recording, so by the deadline it holds 10 x 32 ms
        // = 320 ms of audio, past min_hold_ms (250). Audio delivered after
        // the release is the hangover doing its job, not the user holding
        // the key, so the gate must still discard the tap.
        Harness h;
        auto engine = MakeEngine(h);
        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        h.vad.SetSpeech(true);
        const std::vector<float> chunk(kChunkSamples, 0.3f);
        for (int i = 0; i < 4; ++i) {  // 120 ms hold, 2048 samples
            h.clock.Advance(30);
            h.capture.Append(chunk);
        }
        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        REQUIRE(h.capture.capturing.load() == true);  // inside the tail window

        // Tail frames land while the mic stays hot: +6 x 512 = 3072
        // samples, all delivered after the release.
        for (int i = 0; i < 6; ++i) {
            h.clock.Advance(30);
            h.capture.Append(chunk);
        }
        FinishReleaseHangover(h, *engine);

        CHECK(h.stt.transcribe_count == 0);
        CHECK(h.injector.injected.empty());
        CHECK(HasStatus(h.sink.statuses, "tap ignored: shorter than min_hold_ms"));
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
    }
    SUBCASE("a hold of exactly min_hold_ms is long enough") {
        Harness h;
        auto engine = MakeEngine(h);
        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        h.vad.SetSpeech(true);
        const std::vector<float> chunk(kChunkSamples, 0.3f);
        for (int i = 0; i < 5; ++i) {
            h.clock.Advance(50);
            h.capture.Append(chunk);
        }
        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        FinishReleaseHangover(h, *engine);
        REQUIRE(h.injector.injected.size() == 1);
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
    }
    SUBCASE("the recorded audio duration counts as the hold when the clock is frozen") {
        // The hold is measured as max(wall-clock hold, recorded duration):
        // a capture can never hold less audio than it recorded, so this is
        // the same check in production - it merely also covers clocks that
        // do not tick while audio is appended (the streaming test pattern).
        Harness h;
        auto engine = MakeEngine(h);
        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        h.vad.SetSpeech(true);
        const std::vector<float> chunk(kChunkSamples, 0.3f);
        for (int i = 0; i < 100; ++i) {
            h.capture.Append(chunk);  // 100 x 32 ms = 3200 ms of audio, no clock time
        }
        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        FinishReleaseHangover(h, *engine);
        REQUIRE(h.injector.injected.size() == 1);
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
    }
    SUBCASE("a raised min_hold_ms actually debounces") {
        // The W01-3 headline: with the TUI at min_hold_ms = 2000 the same
        // 320 ms speech-catch is discarded, pre-fix it was injected.
        Harness h;
        h.settings.min_hold_ms = 2000;
        auto engine = MakeEngine(h);
        PressAndSpeak(h, *engine);
        CHECK(h.stt.transcribe_count == 0);
        CHECK(h.injector.injected.empty());
        CHECK(HasStatus(h.sink.statuses, "tap ignored: shorter than min_hold_ms"));
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
    }
}

// ---------------------------------------------------------------------------
// W03-1: hallucination filter wired into the engine
// ---------------------------------------------------------------------------

TEST_CASE("hallucination-only transcripts take the empty/no-inject path") {
    SUBCASE("marker-only transcripts are not injected") {
        Harness h;
        h.stt.transcript = "[BLANK_AUDIO]";
        auto engine = MakeEngine(h);
        PressAndSpeak(h, *engine);
        CHECK(h.stt.transcribe_count == 1);
        CHECK(h.injector.injected.empty());
        CHECK(HasStatus(h.sink.statuses, "nothing to inject"));
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
    }
    SUBCASE("(music) alone is dropped as well") {
        Harness h;
        h.stt.transcript = "(music)";
        auto engine = MakeEngine(h);
        PressAndSpeak(h, *engine);
        CHECK(h.injector.injected.empty());
        CHECK(HasStatus(h.sink.statuses, "nothing to inject"));
    }
    SUBCASE("speech with an embedded marker passes through") {
        Harness h;
        h.stt.transcript = "hello world with (music) inside";
        auto engine = MakeEngine(h);
        PressAndSpeak(h, *engine);
        REQUIRE(h.injector.injected.size() == 1);
        CHECK(h.injector.injected[0] == "hello world with (music) inside");
    }
    SUBCASE("command mode with a hallucination-only instruction never calls the LLM") {
        CommandHarness h{EngineSettings{}};
        h.stt.transcript = "[BLANK_AUDIO]";
        h.Run();
        CHECK(h.fsm.GetCurrentState() == State::IDLE);
        CHECK(h.command_llm.calls.load() == 0);
        CHECK(h.injector.injected.empty());
        CHECK(HasStatus(h.sink.statuses, "nothing to inject"));
        // The pending selection was dropped and the clipboard restored.
        CHECK(h.selection.restore_count == 1);
    }
}

// ---------------------------------------------------------------------------
// W03-6: preserve_sentinels knob (atomic) reaches the cleanup prompt
// ---------------------------------------------------------------------------

TEST_CASE("preserve_sentinels reaches the composed cleanup prompt") {
    ScriptedLlm llm;
    DictationCleanup cleanup(&llm);
    const std::string raw = "this sentence has enough words to clean";

    cleanup.SetPreserveSentinels(true);
    CHECK(cleanup.Process(raw) == raw);
    REQUIRE(llm.call_count == 1);
    CHECK(llm.last_prompt.find(SpokenCommandProcessor::SentinelPreservationHint()) !=
          std::string::npos);

    cleanup.SetPreserveSentinels(false);
    CHECK(cleanup.Process(raw) == raw);
    REQUIRE(llm.call_count == 2);
    CHECK(llm.last_prompt.find(SpokenCommandProcessor::SentinelPreservationHint()) ==
          std::string::npos);
}

// ---------------------------------------------------------------------------
// W02-5: quiet_speech_boost schema row restored
// ---------------------------------------------------------------------------

TEST_CASE("quiet_speech_boost is a persisted schema row again") {
    // Shape first: a Bool row defaulting to false (the EngineTypes default
    // the engine consumes - DictationEngine reads it on the streaming commit
    // and one-shot/tail gain paths).
    bool found = false;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == "quiet_speech_boost") {
            found = true;
            CHECK(entry.type == SettingsStore::Type::Bool);
            CHECK(entry.default_value == 0.0);
        }
    }
    REQUIRE(found);

    // Then behavior: on a fresh store the default loads, and SetBool
    // persists (SetBool on a non-schema key silently drops the write - the
    // exact W02-5 trap).
    const std::string dir = TempDir("schema");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    {
        SettingsStore store(cfg);
        CHECK(store.HasKey("quiet_speech_boost"));
        CHECK(store.GetBool("quiet_speech_boost") == false);
        store.SetBool("quiet_speech_boost", true);
        store.Save();
    }
    {
        SettingsStore store(cfg);
        CHECK(store.GetBool("quiet_speech_boost") == true);
    }
}
