// Command-mode coverage restored (kink 6, 2026-12-19; supersedes the D-9
// deleted tests/test_command.cpp). The old file asserted the pre-namespace
// API and needed controller move-assignment ("fixing = restructuring the
// harness" per docs/agent-ops/20261202-ubuntu-prod-ld/d9-orphan-tests.txt).
// This rewrite is unit-level against the CURRENT CommandModeController API
// (BeginSelection/Run/CancelPending) with local fakes, plus one integration
// case through DictationEngine's command-mode wiring (SetCommandController +
// EngineEventType::CommandMode), which is the path main.cpp actually uses.

#include "Fakes.h"

#include "core/CommandModeController.h"
#include "core/DictationCleanup.h"
#include "core/DictationEngine.h"
#include "core/TextPipeline.h"

#include <doctest/doctest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace {

using namespace lwf_test;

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

// LLM that outlives any sane timeout, for the Run() timeout path.
class SlowLlm final : public ILlmProvider {
public:
    std::atomic<int> call_count{0};
    std::atomic<int> cancel_count{0};

    std::string Process(const std::string&, const std::string&) override {
        call_count.fetch_add(1, std::memory_order_relaxed);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        return "too late";
    }

    void RequestCancel() override { cancel_count.fetch_add(1, std::memory_order_relaxed); }
};

TEST_CASE("begin selection: capture, idempotence, empty rejection") {
    SUBCASE("a real selection is captured once; a second begin is idempotent") {
        FakeSelectionCapture capture;
        ScriptedLlm llm;
        RecordingInjector injector;
        CommandModeController controller(capture, &llm, injector);

        CHECK(controller.BeginSelection());
        CHECK(capture.capture_count == 1);
        CHECK(controller.BeginSelection());
        CHECK(capture.capture_count == 1);  // pending selection reused
    }

    SUBCASE("no selection available reports and restores the clipboard") {
        FakeSelectionCapture capture;
        capture.selection = std::nullopt;
        ScriptedLlm llm;
        RecordingInjector injector;
        CommandModeController controller(capture, &llm, injector);

        CHECK_FALSE(controller.BeginSelection());
        CHECK(capture.restore_count == 1);
        CHECK(capture.capture_count == 1);

        // Run() without a pending selection falls back to BeginSelection and
        // reports the same failure.
        const CommandModeController::Result result = controller.Run("fix grammar", 1000);
        CHECK_FALSE(result.ok);
        CHECK(result.code == ErrorCode::Unknown);
        CHECK(result.error == "Select some text first");
        CHECK(capture.restore_count == 2);
        CHECK(llm.call_count == 0);
    }

    SUBCASE("a whitespace-only selection counts as no selection") {
        FakeSelectionCapture capture;
        capture.selection = std::string("   \t\n  ");
        ScriptedLlm llm;
        RecordingInjector injector;
        CommandModeController controller(capture, &llm, injector);

        CHECK_FALSE(controller.BeginSelection());
        CHECK(capture.restore_count == 1);
    }
}

TEST_CASE("run: null llm reports ModelMissing before touching anything") {
    FakeSelectionCapture capture;
    RecordingInjector injector;
    CommandModeController controller(capture, nullptr, injector);

    const CommandModeController::Result result = controller.Run("fix grammar", 1000);
    CHECK_FALSE(result.ok);
    CHECK(result.code == ErrorCode::ModelMissing);
    CHECK(result.error == "Command mode needs the language model");
    CHECK(capture.capture_count == 0);  // never captured
    CHECK(capture.restore_count == 0);  // nothing to restore
}

TEST_CASE("run: edits the pending selection end to end") {
    SUBCASE("injected text is trimmed, prompt embeds the instruction") {
        FakeSelectionCapture capture;
        ScriptedLlm llm;
        llm.reply = "  the edited sentence  \n";
        RecordingInjector injector;
        CommandModeController controller(capture, &llm, injector);

        REQUIRE(controller.BeginSelection());
        const CommandModeController::Result result = controller.Run("make it formal", 2000);
        REQUIRE(result.ok);
        CHECK(result.edited_text == "the edited sentence");  // trimmed
        REQUIRE(injector.injected.size() == 1);
        CHECK(injector.injected[0] == "the edited sentence");
        CHECK(llm.last_text == "the selected sentence goes here");  // selection, raw
        CHECK(llm.last_prompt.find("You edit text") != std::string::npos);
        CHECK(llm.last_prompt.find("make it formal") != std::string::npos);
        // clipboard restored exactly once and the pending state is consumed
        CHECK(capture.restore_count == 1);
        CHECK(capture.capture_count == 1);
    }

    SUBCASE("run without an explicit begin captures on demand") {
        FakeSelectionCapture capture;
        ScriptedLlm llm;
        llm.reply = "edited";
        RecordingInjector injector;
        CommandModeController controller(capture, &llm, injector);

        const CommandModeController::Result result = controller.Run("shorten", 2000);
        CHECK(result.ok);
        CHECK(capture.capture_count == 1);  // Run's internal BeginSelection
        CHECK(llm.call_count == 1);
    }

    SUBCASE("non-ascii replies pass through untouched") {
        FakeSelectionCapture capture;
        ScriptedLlm llm;
        llm.reply = "caf\xc3\xa9 r\xc3\xa9sum\xc3\xa9";
        RecordingInjector injector;
        CommandModeController controller(capture, &llm, injector);

        const CommandModeController::Result result = controller.Run("keep language", 2000);
        REQUIRE(result.ok);
        CHECK(result.edited_text == "caf\xc3\xa9 r\xc3\xa9sum\xc3\xa9");
    }
}

TEST_CASE("run: unusable replies map to LlmFailed and restore the clipboard") {
    SUBCASE("llm throws") {
        FakeSelectionCapture capture;
        ScriptedLlm llm;
        llm.fail = true;
        RecordingInjector injector;
        CommandModeController controller(capture, &llm, injector);

        REQUIRE(controller.BeginSelection());
        const CommandModeController::Result result = controller.Run("fix", 2000);
        CHECK_FALSE(result.ok);
        CHECK(result.code == ErrorCode::LlmFailed);
        CHECK(std::string(result.error).find("llm exploded") != std::string::npos);
        CHECK(capture.restore_count == 1);
        CHECK(injector.injected.empty());
    }

    SUBCASE("empty reply") {
        FakeSelectionCapture capture;
        ScriptedLlm llm;
        llm.reply = "   ";
        RecordingInjector injector;
        CommandModeController controller(capture, &llm, injector);

        const CommandModeController::Result result = controller.Run("fix", 2000);
        CHECK_FALSE(result.ok);
        CHECK(result.code == ErrorCode::LlmFailed);
        CHECK(result.error == "The model did not return usable edited text");
        CHECK(capture.restore_count == 1);
    }

    SUBCASE("preamble replies are rejected") {
        struct Case {
            const char* reply;
            bool ok;
        };
        const Case cases[] = {
            // classic assistant preambles with boundary punctuation
            {"Sure, here is the edited text", false},
            {"Here is: the edited text", false},
            {"Here's the edited text", false},
            {"Certainly! the edited text", false},
            {"As an AI language model I cannot", false},
            // "sure" merely as a prefix of a word is NOT a preamble
            {"Surely the edited text", true},
            // preamble detection is case-insensitive
            {"SURE here is it", false},
        };
        for (const Case& c : cases) {
            FakeSelectionCapture capture;
            ScriptedLlm llm;
            llm.reply = c.reply;
            RecordingInjector injector;
            CommandModeController controller(capture, &llm, injector);
            CAPTURE(c.reply);
            const CommandModeController::Result result = controller.Run("fix", 2000);
            CHECK(result.ok == c.ok);
            if (!c.ok) {
                CHECK(capture.restore_count == 1);
                CHECK(injector.injected.empty());
            } else {
                CHECK(injector.injected.size() == 1);
            }
        }
    }
}

TEST_CASE("run: llm timeout cancels, restores and reports LlmTimeout") {
    FakeSelectionCapture capture;
    SlowLlm llm;
    RecordingInjector injector;
    CommandModeController controller(capture, &llm, injector);

    REQUIRE(controller.BeginSelection());
    const CommandModeController::Result result = controller.Run("fix", 50);
    CHECK_FALSE(result.ok);
    CHECK(result.code == ErrorCode::LlmTimeout);
    CHECK(result.error == "Command mode timed out");
    CHECK(llm.call_count.load() == 1);
    CHECK(llm.cancel_count.load() == 1);  // RequestCancel fired on timeout
    CHECK(capture.restore_count == 1);
    CHECK(injector.injected.empty());
}

TEST_CASE("cancel pending restores once and resets") {
    FakeSelectionCapture capture;
    ScriptedLlm llm;
    RecordingInjector injector;
    CommandModeController controller(capture, &llm, injector);

    REQUIRE(controller.BeginSelection());
    controller.CancelPending();
    CHECK(capture.restore_count == 1);

    // no pending selection anymore: a second cancel is a no-op
    controller.CancelPending();
    CHECK(capture.restore_count == 1);

    // a fresh begin re-captures
    CHECK(controller.BeginSelection());
    CHECK(capture.capture_count == 2);
}

// Integration: the wiring main.cpp actually uses - the engine's command-mode
// event arms selection capture, the spoken transcription becomes the
// instruction, and the edited text lands in the injector + LastText.
TEST_CASE("engine command mode edits the selection end to end") {
    FakeClock clock;
    FakeAudioCapture capture;
    ScriptedVad vad{false};
    FakeStt stt;
    stt.transcript = "make it formal";  // the spoken instruction
    PassthroughLlm pipeline_llm;
    DictationCleanup cleanup{&pipeline_llm};
    TextPipeline pipeline{cleanup};
    RecordingInjector injector;
    DictationFSM fsm;
    RecordingSink sink;
    EngineSettings settings;
    FakeSelectionCapture selection;
    ScriptedLlm command_llm;
    command_llm.reply = "the edited sentence";
    CommandModeController controller(selection, &command_llm, injector);

    DictationEngine engine(capture, &vad, stt, pipeline, injector, fsm, clock, sink, settings);
    engine.SetCommandController(&controller);

    engine.PostEvent(EngineEventType::CommandMode);
    engine.ProcessOne(0);
    CHECK(fsm.GetCurrentState() == State::ARMED);
    CHECK(selection.capture_count == 1);

    vad.SetSpeech(true);
    const std::vector<float> chunk(512, 0.3f);
    for (int i = 0; i < 4; ++i) {
        // W01-3: 4 x 80 ms = 320 ms > the default min_hold_ms (250), so the
        // spoken instruction is long enough to be treated as dictation.
        clock.Advance(80);
        capture.Append(chunk);
    }
    engine.PostEvent(EngineEventType::PttRelease);
    engine.ProcessOne(0);
    // Issue #25: the release arms the default 200 ms tail window; push the
    // fake clock past it and run one more engine turn so the command edit
    // completes here.
    clock.Advance(201);
    engine.ProcessOne(0);

    CHECK(fsm.GetCurrentState() == State::IDLE);
    REQUIRE(injector.injected.size() == 1);
    CHECK(injector.injected[0] == "the edited sentence");
    CHECK(command_llm.last_text == "the selected sentence goes here");
    CHECK(command_llm.last_prompt.find("make it formal") != std::string::npos);
    CHECK(engine.LastText() == "the edited sentence");
    CHECK(selection.restore_count >= 1);
}

TEST_CASE("engine command mode without a selection reports and stays idle") {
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
    EngineSettings settings;
    FakeSelectionCapture selection;
    selection.selection = std::nullopt;
    ScriptedLlm command_llm;
    CommandModeController controller(selection, &command_llm, injector);

    DictationEngine engine(capture, &vad, stt, pipeline, injector, fsm, clock, sink, settings);
    engine.SetCommandController(&controller);

    engine.PostEvent(EngineEventType::CommandMode);
    engine.ProcessOne(0);

    CHECK(fsm.GetCurrentState() == State::IDLE);
    CHECK(selection.restore_count == 1);
    CHECK(capture.start_count == 0);  // capture never began
    CHECK(command_llm.call_count == 0);
}

}
