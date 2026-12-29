#include <doctest/doctest.h>
#include "test_env.h"

#include "core/DictationFSM.h"
#include "core/SettingsStore.h"
#include "os/LinuxProcess.h"
#include "os/LinuxTrayModel.h"
#include "os/LinuxTrayStateSource.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using lwf::tray::MakeMenu;
using lwf::tray::MakeTrayView;
using lwf::tray::ReduceTrayState;
using lwf::tray::TrayAction;
using lwf::tray::TraySnapshot;
using lwf::tray::TrayState;
using lwf::tray::TrayStateSink;
using lwf::tray::TrayStateTracker;
using lwf::tray::TrayView;

namespace {

// The state words the view renders, in TrayState order. The view is built
// from this fixed vocabulary only.
const char* const kWords[] = {"idle", "listening", "transcribing", "paused", "error"};

TrayState EveryState[] = {TrayState::Idle, TrayState::Listening, TrayState::Transcribing,
                          TrayState::Paused, TrayState::Error};

// Records every snapshot the tracker hands to a sink, in order.
class RecordingSink final : public TrayStateSink {
public:
    void OnTrayState(TraySnapshot snapshot) override { received.push_back(snapshot); }
    std::vector<TraySnapshot> received;
};

bool Contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

// A PATH pointing at a pid-scoped temp dir where a test plants fake
// executables (the same pattern as tests/test_linux_notifier.cpp), plus a
// save/restore of $TERMINAL - unset while the fixture lives, so a terminal
// configured on the test machine cannot change what a case observes. Both
// are restored on destruction.
class FakeTerminalEnv {
public:
    FakeTerminalEnv()
        : dir_(std::filesystem::temp_directory_path() /
               ("lwf-fake-bin-tray-" + std::to_string(::getpid()))) {
        std::filesystem::create_directories(dir_);
        old_path_ = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
        lwf_test::SetEnv("PATH", dir_.c_str());
        SaveTerminal();
        lwf_test::UnsetEnv("TERMINAL");
    }
    ~FakeTerminalEnv() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        lwf_test::SetEnv("PATH", old_path_.c_str());
        RestoreTerminal();
    }
    FakeTerminalEnv(const FakeTerminalEnv&) = delete;
    FakeTerminalEnv& operator=(const FakeTerminalEnv&) = delete;

    void Plant(const std::string& name) {
        const std::filesystem::path script = dir_ / name;
        std::ofstream(script) << "#!/bin/sh\nexit 0\n";
        std::filesystem::permissions(script,
                                     std::filesystem::perms::owner_exec |
                                         std::filesystem::perms::group_exec |
                                         std::filesystem::perms::others_exec |
                                         std::filesystem::perms::owner_read |
                                         std::filesystem::perms::group_read |
                                         std::filesystem::perms::others_read);
    }

    void SetTerminal(const std::string& value) { lwf_test::SetEnv("TERMINAL", value.c_str()); }
    void UnsetTerminal() { lwf_test::UnsetEnv("TERMINAL"); }
    const std::filesystem::path& dir() const { return dir_; }

private:
    void SaveTerminal() {
        const char* current = std::getenv("TERMINAL");
        had_terminal_ = current != nullptr;
        old_terminal_ = current != nullptr ? current : "";
    }
    void RestoreTerminal() {
        if (had_terminal_) {
            lwf_test::SetEnv("TERMINAL", old_terminal_.c_str());
        } else {
            lwf_test::UnsetEnv("TERMINAL");
        }
    }

    std::filesystem::path dir_;
    std::string old_path_;
    bool had_terminal_ = false;
    std::string old_terminal_;
};

bool HasShellSyntax(const std::string& text) {
    for (const char ch : text) {
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == ';' || ch == '|' || ch == '&' ||
            ch == '$' || ch == '`' || ch == '>' || ch == '<' || ch == '(' || ch == ')' ||
            ch == '\'' || ch == '"' || ch == '\\') {
            return true;
        }
    }
    return false;
}

}  // namespace

// ---- view ---------------------------------------------------------------

TEST_CASE("tray view maps every state to a fixed status word and tooltip") {
    for (std::size_t i = 0; i < 5; ++i) {
        const TrayState state = EveryState[i];
        const TrayView view = MakeTrayView(state, true);
        CHECK(lwf::tray::ToString(state) == kWords[i]);
        CHECK(view.tooltip == std::string("Local WisperFlow - ") + kWords[i]);
        CHECK(view.status_item_label == std::string("Status: ") + kWords[i]);
        CHECK(view.title == "Local WisperFlow");
    }
    CHECK(MakeTrayView(TrayState::Idle, true).status == "Passive");
    CHECK(MakeTrayView(TrayState::Listening, true).status == "Active");
    CHECK(MakeTrayView(TrayState::Transcribing, true).status == "Active");
    CHECK(MakeTrayView(TrayState::Paused, true).status == "Active");
    CHECK(MakeTrayView(TrayState::Error, true).status == "NeedsAttention");
}

TEST_CASE("tray view uses the one themed icon the project already ships") {
    // src/os/LinuxNotifier.cpp sends notify-send --icon audio-input-microphone;
    // the repo knows no muted or busy variant, so no state invents one.
    for (const TrayState state : EveryState) {
        CHECK(MakeTrayView(state, true).icon_name == "audio-input-microphone");
        CHECK(MakeTrayView(state, false).icon_name == "audio-input-microphone");
    }
}

TEST_CASE("tray view never renders the error text") {
    // Engine error details can carry a model path or a redacted secret; a
    // tooltip is a hover surface, so the Error view stays the fixed word.
    const std::string error_text = "/home/me/.local/share/lwf/models/ggml-base.en.bin "
                                   "key=sk-live-123 transcript: my password is hunter2";
    const TrayView view = MakeTrayView(TrayState::Error, true, error_text);
    CHECK(view.tooltip == "Local WisperFlow - error");
    CHECK(view.status_item_label == "Status: error");
    CHECK(view.title == "Local WisperFlow");
    CHECK(view.pause_item_label == "Paused");
    CHECK_FALSE(Contains(view.tooltip, error_text));
    CHECK_FALSE(Contains(view.tooltip, "home"));
    CHECK_FALSE(Contains(view.tooltip, "/"));
    CHECK_FALSE(Contains(view.tooltip, "sk-live"));
    CHECK_FALSE(Contains(view.status_item_label, "hunter2"));
    CHECK_FALSE(Contains(view.title, "password"));
    // The same holds for every other state: the argument is ignored, not
    // "sanitized", so nothing variable can ever reach a rendered field.
    for (const TrayState state : EveryState) {
        const TrayView other = MakeTrayView(state, true, error_text);
        CHECK_FALSE(Contains(other.tooltip, error_text));
        CHECK_FALSE(Contains(other.status_item_label, error_text));
        CHECK_FALSE(Contains(other.pause_item_label, error_text));
    }
}

TEST_CASE("pause item follows the pause flag regardless of the shown state") {
    // The row is a check item named after the state it shows: ticked means
    // dictation is paused, whatever state word is displayed above it.
    for (const TrayState state : EveryState) {
        INFO(lwf::tray::ToString(state));
        const TrayView enabled = MakeTrayView(state, true);
        CHECK(enabled.pause_item_label == "Paused");
        CHECK_FALSE(enabled.pause_item_checked);
        const TrayView paused = MakeTrayView(state, false);
        CHECK(paused.pause_item_label == "Paused");
        CHECK(paused.pause_item_checked);
    }
    // The combination the reduced state cannot express on its own: an error
    // latched while dictation is paused still shows the ticked Paused row.
    const TrayView latched = MakeTrayView(TrayState::Error, false);
    CHECK(latched.status == "NeedsAttention");
    CHECK(latched.tooltip == "Local WisperFlow - error");
    CHECK(latched.pause_item_label == "Paused");
    CHECK(latched.pause_item_checked);
}

// ---- menu ---------------------------------------------------------------

TEST_CASE("menu ids are stable and round-trip through their actions") {
    const std::vector<lwf::tray::TrayMenuItem> menu = MakeMenu(MakeTrayView(TrayState::Idle, true));
    REQUIRE(menu.size() == 3);
    CHECK(menu[0].id == 1);
    CHECK(menu[1].id == 2);
    CHECK(menu[2].id == 3);
    CHECK(lwf::tray::kMenuIdStatus == 1);
    CHECK(lwf::tray::kMenuIdTogglePause == 2);
    CHECK(lwf::tray::kMenuIdSettings == 3);
    CHECK(lwf::tray::ActionForMenuId(1) == TrayAction::NoOp);
    CHECK(lwf::tray::ActionForMenuId(2) == TrayAction::TogglePause);
    CHECK(lwf::tray::ActionForMenuId(3) == TrayAction::OpenSettings);
    CHECK(lwf::tray::ActionForMenuId(0) == TrayAction::NoOp);
    CHECK(lwf::tray::ActionForMenuId(-1) == TrayAction::NoOp);
    CHECK(lwf::tray::ActionForMenuId(4) == TrayAction::NoOp);
    CHECK(lwf::tray::ActionForMenuId(99) == TrayAction::NoOp);
}

TEST_CASE("menu renders the status row disabled and the pause row as a check item") {
    const TrayView paused = MakeTrayView(TrayState::Paused, false);
    const std::vector<lwf::tray::TrayMenuItem> menu = MakeMenu(paused);
    REQUIRE(menu.size() == 3);
    CHECK(menu[0].label == "Status: paused");
    CHECK_FALSE(menu[0].enabled);
    CHECK_FALSE(menu[0].checkable);
    CHECK(menu[1].label == "Paused");
    CHECK(menu[1].enabled);
    CHECK(menu[1].checkable);
    CHECK(menu[1].checked);
    CHECK(menu[2].label == "Settings");
    CHECK(menu[2].enabled);
    CHECK_FALSE(menu[2].checkable);

    const TrayView listening = MakeTrayView(TrayState::Listening, true);
    const std::vector<lwf::tray::TrayMenuItem> live = MakeMenu(listening);
    REQUIRE(live.size() == 3);
    CHECK(live[0].label == "Status: listening");
    CHECK(live[1].label == "Paused");
    CHECK(live[1].checkable);
    CHECK_FALSE(live[1].checked);
}

// ---- reducer ------------------------------------------------------------

TEST_CASE("reducer precedence is error, paused, transcribing, listening, idle") {
    // Columns: dictation_enabled, mic_open, transcribing, error_active.
    struct Row {
        bool enabled;
        bool mic_open;
        bool transcribing;
        bool error;
        TrayState expected;
    };
    const Row rows[] = {
        {true, false, false, false, TrayState::Idle},
        {true, true, false, false, TrayState::Listening},
        {true, false, true, false, TrayState::Transcribing},
        {true, true, true, false, TrayState::Transcribing},
        {true, false, false, true, TrayState::Error},
        {true, true, false, true, TrayState::Error},
        {true, false, true, true, TrayState::Error},
        {true, true, true, true, TrayState::Error},
        {false, false, false, false, TrayState::Paused},
        {false, true, false, false, TrayState::Paused},
        {false, false, true, false, TrayState::Paused},
        {false, true, true, false, TrayState::Paused},
        {false, false, false, true, TrayState::Error},
        {false, true, false, true, TrayState::Error},
        {false, false, true, true, TrayState::Error},
        {false, true, true, true, TrayState::Error},
    };
    for (const Row& row : rows) {
        CHECK(ReduceTrayState(row.enabled, row.mic_open, row.transcribing, row.error) ==
              row.expected);
    }
}

// ---- tracker ------------------------------------------------------------

TEST_CASE("tracker dedups unchanged snapshots and re-emits after a change") {
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, true);
    REQUIRE(sink->received.size() == 1);
    CHECK(sink->received[0].state == TrayState::Idle);
    CHECK(sink->received[0].dictation_enabled);
    CHECK(sink->received[0].detail.empty());

    // The same inputs again: nothing.
    tracker.OnFsmState(State::IDLE);
    tracker.SetDictationEnabled(true);
    CHECK(sink->received.size() == 1);

    tracker.OnFsmState(State::ARMED);
    REQUIRE(sink->received.size() == 2);
    CHECK(sink->received[1].state == TrayState::Listening);

    // CAPTURING is still "listening": no new emission.
    tracker.OnFsmState(State::CAPTURING);
    CHECK(sink->received.size() == 2);

    tracker.OnFsmState(State::TRANSCRIBING);
    REQUIRE(sink->received.size() == 3);
    CHECK(sink->received[2].state == TrayState::Transcribing);
    tracker.OnFsmState(State::POSTPROCESSING);
    tracker.OnFsmState(State::EMITTING);
    CHECK(sink->received.size() == 3);

    tracker.OnFsmState(State::IDLE);
    REQUIRE(sink->received.size() == 4);
    CHECK(sink->received[3].state == TrayState::Idle);
    tracker.OnFsmState(State::IDLE);
    CHECK(sink->received.size() == 4);
}

TEST_CASE("every fsm state maps onto the tray session flags") {
    struct Row {
        State fsm;
        TrayState expected;
    };
    const Row rows[] = {
        {State::IDLE, TrayState::Idle},
        {State::ARMED, TrayState::Listening},
        {State::CAPTURING, TrayState::Listening},
        {State::TRANSCRIBING, TrayState::Transcribing},
        {State::POSTPROCESSING, TrayState::Transcribing},
        {State::EMITTING, TrayState::Transcribing},
    };
    for (const Row& row : rows) {
        auto sink = std::make_shared<RecordingSink>();
        TrayStateTracker tracker(sink, true);
        tracker.OnFsmState(row.fsm);
        if (row.fsm == State::IDLE) {
            // The tracker already starts idle: a redundant IDLE is not a change.
            CHECK(sink->received.size() == 1);
        } else {
            REQUIRE(sink->received.size() == 2);
            CHECK(sink->received[1].state == row.expected);
        }
        CHECK(tracker.Current().state == row.expected);
    }
}

TEST_CASE("tracker latches an error until the next attempt starts") {
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, true);
    tracker.OnFsmState(State::TRANSCRIBING);
    REQUIRE(sink->received.size() == 2);

    // The engine emits the error BEFORE it fails the FSM back to IDLE, so
    // returning to idle must not clear the latch.
    tracker.OnError(ErrorCode::SttFailed);
    REQUIRE(sink->received.size() == 3);
    CHECK(sink->received[2].state == TrayState::Error);
    CHECK(sink->received[2].detail == "SttFailed");
    tracker.OnFsmState(State::IDLE);
    CHECK(sink->received.size() == 3);
    CHECK(tracker.Current().state == TrayState::Error);
    tracker.OnFsmState(State::IDLE);
    CHECK(sink->received.size() == 3);

    // The next session opening (ARMED or CAPTURING) is a new attempt.
    tracker.OnFsmState(State::ARMED);
    REQUIRE(sink->received.size() == 4);
    CHECK(sink->received[3].state == TrayState::Listening);
    CHECK(sink->received[3].detail.empty());
    CHECK(tracker.Current().state == TrayState::Listening);
}

TEST_CASE("tracker clears a latched error on a direct jump to capturing") {
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, true);
    tracker.OnDegraded();
    REQUIRE(sink->received.size() == 2);
    tracker.OnFsmState(State::CAPTURING);
    REQUIRE(sink->received.size() == 3);
    CHECK(sink->received[2].state == TrayState::Listening);
}

TEST_CASE("tracker keeps a latched error while the capture stays open") {
    // MicLost fires while the FSM is still CAPTURING; the capture closing
    // afterwards is not a new attempt, so the error survives until the
    // next session opens.
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, true);
    tracker.OnFsmState(State::CAPTURING);
    tracker.OnError(ErrorCode::MicLost);
    REQUIRE(sink->received.size() == 3);
    CHECK(sink->received[2].state == TrayState::Error);
    // A redundant CAPTURING (VAD speech during an open capture) is not a new
    // attempt: the latch must survive it, not just the return to IDLE.
    tracker.OnFsmState(State::CAPTURING);
    CHECK(sink->received.size() == 3);
    tracker.OnFsmState(State::IDLE);
    CHECK(sink->received.size() == 3);
    CHECK(tracker.Current().state == TrayState::Error);
}

TEST_CASE("tracker re-emits a different error reason but not the same one") {
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, true);
    tracker.OnError(ErrorCode::SttFailed);
    REQUIRE(sink->received.size() == 2);
    tracker.OnError(ErrorCode::SttFailed);
    CHECK(sink->received.size() == 2);
    tracker.OnError(ErrorCode::MicUnavailable);
    REQUIRE(sink->received.size() == 3);
    CHECK(sink->received[2].state == TrayState::Error);
    CHECK(sink->received[2].detail == "MicUnavailable");
    CHECK(tracker.Current().detail == "MicUnavailable");
}

TEST_CASE("tracker keeps the pause flag truthful while an error is latched") {
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, true);
    tracker.OnDegraded();
    REQUIRE(sink->received.size() == 2);
    CHECK(sink->received[1].state == TrayState::Error);

    // Pausing while an error is shown: the state stays Error (precedence)
    // but the snapshot changes, so the menu's Paused row can tick.
    tracker.SetDictationEnabled(false);
    REQUIRE(sink->received.size() == 3);
    CHECK(sink->received[2].state == TrayState::Error);
    CHECK_FALSE(sink->received[2].dictation_enabled);
    tracker.SetDictationEnabled(false);
    CHECK(sink->received.size() == 3);

    const TrayView view = MakeTrayView(sink->received[2].state, sink->received[2].dictation_enabled,
                                       sink->received[2].detail);
    CHECK(view.pause_item_label == "Paused");
    CHECK(view.pause_item_checked);
    CHECK(view.tooltip == "Local WisperFlow - error");

    tracker.SetDictationEnabled(true);
    REQUIRE(sink->received.size() == 4);
    CHECK(sink->received[3].state == TrayState::Error);
    CHECK(sink->received[3].dictation_enabled);
}

TEST_CASE("pause shows once the capture has closed") {
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, true);
    tracker.OnFsmState(State::CAPTURING);
    REQUIRE(sink->received.size() == 2);
    CHECK(sink->received[1].state == TrayState::Listening);
    // A pause landing mid-session: the engine cancels the capture; while
    // the FSM has not returned yet the reduced state is already Paused.
    tracker.SetDictationEnabled(false);
    REQUIRE(sink->received.size() == 3);
    CHECK(sink->received[2].state == TrayState::Paused);
    tracker.OnFsmState(State::IDLE);
    CHECK(sink->received.size() == 3);
    CHECK(tracker.Current().state == TrayState::Paused);
    tracker.OnFsmState(State::ARMED);
    CHECK(sink->received.size() == 3);  // paused wins over listening
    CHECK(tracker.Current().state == TrayState::Paused);
    tracker.SetDictationEnabled(true);
    REQUIRE(sink->received.size() == 4);
    CHECK(sink->received[3].state == TrayState::Listening);
}

TEST_CASE("a produced dictation clears a latched error") {
    // The Retry path never touches the FSM, so only the result callback
    // tells the tracker that the attempt eventually succeeded.
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, true);
    tracker.OnError(ErrorCode::SttFailed);
    REQUIRE(sink->received.size() == 2);
    tracker.OnDictationResult();
    REQUIRE(sink->received.size() == 3);
    CHECK(sink->received[2].state == TrayState::Idle);
    CHECK(sink->received[2].detail.empty());
    tracker.OnDictationResult();
    CHECK(sink->received.size() == 3);
}

TEST_CASE("tracker starts from the startup pause flag") {
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(sink, false);
    REQUIRE(sink->received.size() == 1);
    CHECK(sink->received[0].state == TrayState::Paused);
    CHECK_FALSE(sink->received[0].dictation_enabled);
    tracker.OnFsmState(State::ARMED);
    CHECK(sink->received.size() == 1);  // paused: nothing to re-emit
    CHECK(tracker.Current().state == TrayState::Paused);
}

TEST_CASE("tracker without a sink stays truthful") {
    TrayStateTracker tracker(nullptr, true);
    tracker.OnDegraded();
    tracker.OnFsmState(State::CAPTURING);
    tracker.SetDictationEnabled(false);
    CHECK(tracker.Current().state == TrayState::Paused);
    CHECK_FALSE(tracker.Current().dictation_enabled);
    tracker.SetDictationEnabled(true);
    CHECK(tracker.Current().state == TrayState::Listening);
    CHECK(tracker.Current().detail.empty());
}

TEST_CASE("a sink attached late receives the current snapshot") {
    auto sink = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(nullptr, true);
    tracker.OnDegraded();
    tracker.SetDictationEnabled(false);
    CHECK(sink->received.empty());
    tracker.SetSink(sink);
    REQUIRE(sink->received.size() == 1);
    CHECK(sink->received[0].state == TrayState::Error);
    CHECK_FALSE(sink->received[0].dictation_enabled);
    tracker.OnFsmState(State::IDLE);
    CHECK(sink->received.size() == 1);  // latched error: nothing changed
    // Detaching again is allowed: later changes are merely not delivered.
    tracker.SetSink(nullptr);
    tracker.SetDictationEnabled(true);
    tracker.OnFsmState(State::ARMED);
    CHECK(sink->received.size() == 1);
    CHECK(tracker.Current().state == TrayState::Listening);
}

TEST_CASE("replacing a sink re-emits to the new sink only") {
    auto first = std::make_shared<RecordingSink>();
    auto second = std::make_shared<RecordingSink>();
    TrayStateTracker tracker(first, true);
    REQUIRE(first->received.size() == 1);
    tracker.SetSink(second);
    REQUIRE(second->received.size() == 1);
    CHECK(second->received[0].state == TrayState::Idle);
    tracker.OnError(ErrorCode::MicLost);
    CHECK(first->received.size() == 1);
    REQUIRE(second->received.size() == 2);
    CHECK(second->received[1].state == TrayState::Error);
}

TEST_CASE("null tray sink discards every emission") {
    auto sink = std::make_shared<lwf::tray::NullTrayStateSink>();
    TrayStateTracker tracker(sink, true);
    tracker.OnDegraded();
    tracker.OnFsmState(State::TRANSCRIBING);
    tracker.SetDictationEnabled(false);
    tracker.OnDictationResult();
    CHECK(tracker.Current().state == TrayState::Paused);
    CHECK_FALSE(tracker.Current().dictation_enabled);
}

// ---- settings command ---------------------------------------------------

TEST_CASE("settings command prefers a configured TERMINAL over the well-known emulators") {
    // Issue #84 review, round 1: $TERMINAL is the user's explicit choice and
    // is tried first; without it the well-known emulators follow in order.
    FakeTerminalEnv env;
    env.Plant("xdg-terminal-exec");
    env.Plant("xterm");
    env.SetTerminal("xterm");
    std::vector<std::string> argv = lwf::tray::SettingsCommand();
    REQUIRE(argv.size() == 3);
    CHECK(argv[0] == "xterm");
    CHECK(argv[1] == "-e");
    CHECK(argv[2] == "local-wisper-flow");
    env.UnsetTerminal();
    argv = lwf::tray::SettingsCommand();
    REQUIRE(argv.size() == 2);
    CHECK(argv[0] == "xdg-terminal-exec");
    CHECK(argv[1] == "local-wisper-flow");
}

TEST_CASE("settings command runs TERMINAL -e when nothing else is installed") {
    FakeTerminalEnv env;
    env.Plant("xterm");
    env.SetTerminal("xterm");
    const std::vector<std::string> argv = lwf::tray::SettingsCommand();
    REQUIRE(argv.size() == 3);
    CHECK(argv[0] == "xterm");
    CHECK(argv[1] == "-e");
    CHECK(argv[2] == "local-wisper-flow");
}

TEST_CASE("settings command accepts an absolute TERMINAL path") {
    FakeTerminalEnv env;
    env.Plant("my-terminal");
    env.SetTerminal((env.dir() / "my-terminal").string());
    const std::vector<std::string> argv = lwf::tray::SettingsCommand();
    REQUIRE(argv.size() == 3);
    CHECK(argv[1] == "-e");
}

TEST_CASE("settings command is empty when no terminal is known") {
    FakeTerminalEnv env;
    env.UnsetTerminal();
    CHECK(lwf::tray::SettingsCommand().empty());

    // TERMINAL names something that is not on PATH: launching it would only
    // open a terminal that fails to exec, so the integrator shows a notice.
    env.SetTerminal("definitely-not-a-real-terminal-xyz");
    CHECK(lwf::tray::SettingsCommand().empty());

    env.SetTerminal("");
    CHECK(lwf::tray::SettingsCommand().empty());
}

TEST_CASE("settings command refuses a TERMINAL that looks like a command line") {
    // Such a value is never used, let alone parsed: the next candidate runs
    // instead (xterm here). The command line is always the plain app.
    FakeTerminalEnv env;
    env.Plant("xterm");
    const auto refused = [&env](const std::string& value) {
        const std::vector<std::string> argv = lwf::tray::SettingsCommand();
        CHECK_MESSAGE((argv.empty() || argv[0] != value), "accepted TERMINAL='" << value << "'");
        for (const std::string& arg : argv) {
            CHECK_FALSE(HasShellSyntax(arg));
        }
        return argv;
    };
    const char* rejected[] = {
        "xterm -hold",           // options: we never split on whitespace
        "xterm; rm -rf /",       // shell syntax
        "xterm$(id)",            // expansion
        "xterm `id`",
        "xterm|cat",
        "xterm>out",
        "xterm's",
        "xterm\n",               // a real newline, not the two characters backslash + n
    };
    for (const char* value : rejected) {
        env.SetTerminal(value);
        const std::vector<std::string> argv = refused(value);
        REQUIRE(argv.size() == 3);
        CHECK(argv[0] == "xterm");
        CHECK(argv[1] == "-e");
        CHECK(argv[2] == "local-wisper-flow");
    }
    // A file whose NAME carries shell syntax or whitespace really exists on
    // PATH, so only the token check - not the PATH probe - refuses it.
    env.Plant("xterm;id");
    env.Plant("my terminal");
    env.SetTerminal("xterm;id");
    CHECK(refused("xterm;id")[0] == "xterm");
    env.SetTerminal("my terminal");
    CHECK(refused("my terminal")[0] == "xterm");
    // Nothing else installed: the refusal leaves no way at all.
    std::filesystem::remove(env.dir() / "xterm");
    env.SetTerminal("xterm;id");
    CHECK(lwf::tray::SettingsCommand().empty());
    // Control: the probe itself would have accepted a plain planted name.
    env.Plant("xterm");
    env.SetTerminal("xterm");
    CHECK_FALSE(lwf::tray::SettingsCommand().empty());
}

TEST_CASE("settings command returns argv, never a shell string") {
    FakeTerminalEnv env;
    env.Plant("xdg-terminal-exec");
    env.Plant("xterm");
    env.SetTerminal("xterm");
    std::vector<std::string> argv = lwf::tray::SettingsCommand();
    REQUIRE(argv[0] == "xterm");
    for (const std::string& arg : argv) {
        CHECK_FALSE(HasShellSyntax(arg));
        CHECK(arg != "sh");
        CHECK(arg != "-c");
        CHECK(arg != "bash");
    }
    // Every well-known emulator yields the same shell-free shape, and the
    // real PATH probe walks the documented order as each winner is removed.
    const char* const order[] = {"xdg-terminal-exec", "x-terminal-emulator", "gnome-terminal",
                                 "konsole", "xfce4-terminal", "xterm"};
    for (const char* name : order) {
        env.Plant(name);
    }
    env.UnsetTerminal();
    for (const char* name : order) {
        argv = lwf::tray::SettingsCommand();
        REQUIRE(argv[0] == name);
        for (const std::string& arg : argv) {
            CHECK_FALSE(HasShellSyntax(arg));
            CHECK(arg != "sh");
            CHECK(arg != "-c");
            CHECK(arg != "bash");
        }
        std::filesystem::remove(env.dir() / name);
    }
    CHECK(lwf::tray::SettingsCommand().empty());
}

TEST_CASE("settings command launches the given app") {
    FakeTerminalEnv env;
    env.Plant("xdg-terminal-exec");
    const std::vector<std::string> argv = lwf::tray::SettingsCommand("/proc/self/exe");
    REQUIRE(argv.size() == 2);
    CHECK(argv[0] == "xdg-terminal-exec");
    CHECK(argv[1] == "/proc/self/exe");
}

// ---- terminal selection (issue #84 review, round 1) -------------------------

TEST_CASE("settings command tries TERMINAL, then the well-known emulators in a fixed order") {
    using lwf::tray::BuildSettingsCommand;
    using Vec = std::vector<std::string>;
    // The "installed" set is the test's: no PATH, no environment.
    const auto exists = [](const Vec& installed) {
        return [&installed](const std::string& name) {
            return std::find(installed.begin(), installed.end(), name) != installed.end();
        };
    };
    const auto only = [](const char* name) { return Vec{name}; };
    const auto same = [](const Vec& a, const Vec& b) { return a == b; };
    const Vec all = {"xdg-terminal-exec", "x-terminal-emulator", "gnome-terminal", "konsole",
                     "xfce4-terminal", "xterm"};
    const Vec none;
    REQUIRE(std::size(lwf::tray::kTerminalCandidates) == 6);

    // Nothing installed and no TERMINAL: no way to open the settings.
    CHECK(BuildSettingsCommand("", exists(none), "app").empty());
    // A TERMINAL that is set but unusable is skipped like an unset one.
    CHECK(BuildSettingsCommand("ghost-terminal", exists(none), "app").empty());

    // Each emulator alone, with the option its own documentation defines for
    // the command to run (none for xdg-terminal-exec: the command follows).
    struct Row {
        const char* terminal;
        Vec argv;
    };
    const Row rows[] = {
        {"xdg-terminal-exec", {"xdg-terminal-exec", "app"}},
        {"x-terminal-emulator", {"x-terminal-emulator", "-e", "app"}},
        {"gnome-terminal", {"gnome-terminal", "--", "app"}},
        {"konsole", {"konsole", "-e", "app"}},
        {"xfce4-terminal", {"xfce4-terminal", "-x", "app"}},
        {"xterm", {"xterm", "-e", "app"}},
    };
    for (const Row& row : rows) {
        const Vec argv = BuildSettingsCommand("", exists(only(row.terminal)), "app");
        CHECK_MESSAGE(same(argv, row.argv),
                      "terminal " << row.terminal << " gave " << argv.size() << " arguments");
    }

    // The order: with every emulator installed the first wins, and for every
    // pair the one listed earlier wins.
    CHECK(same(BuildSettingsCommand("", exists(all), "app"), Vec{"xdg-terminal-exec", "app"}));
    for (std::size_t i = 0; i < all.size(); ++i) {
        for (std::size_t j = i + 1; j < all.size(); ++j) {
            const Vec installed = {all[j], all[i]};
            const Vec argv = BuildSettingsCommand("", exists(installed), "app");
            CHECK_MESSAGE((argv[0] == all[i]), all[i] << " should precede " << all[j]);
        }
    }

    // A configured TERMINAL that can be found wins over all of them, with the
    // -e form the project has always used for it.
    Vec installed = {"xdg-terminal-exec", "my-terminal"};
    CHECK(same(BuildSettingsCommand("my-terminal", exists(installed), "app"),
               Vec{"my-terminal", "-e", "app"}));
    installed = {"/opt/bin/my-terminal"};
    CHECK(same(BuildSettingsCommand("/opt/bin/my-terminal", exists(installed), "app"),
               Vec{"/opt/bin/my-terminal", "-e", "app"}));

    // A configured TERMINAL that must not be used - a command line, shell
    // syntax, empty, or a name nothing provides - is skipped, never parsed;
    // the next candidate runs the plain app instead.
    for (const char* bad : {"xterm -hold", "xterm; rm -rf /", "xterm$(id)", "", "ghost-terminal"}) {
        const Vec argv = BuildSettingsCommand(bad, exists(only("xterm")), "app");
        CHECK_MESSAGE(same(argv, Vec{"xterm", "-e", "app"}), "TERMINAL='" << bad << "' was not skipped");
    }
    // With nothing to fall back to, the skipped TERMINAL leaves no way.
    CHECK(BuildSettingsCommand("ghost-terminal", exists(none), "app").empty());

    // The app is one argv element whatever it contains: never split.
    const Vec spaced = BuildSettingsCommand("", exists(only("xterm")), "/opt/my app/local-wisper-flow");
    CHECK(same(spaced, Vec{"xterm", "-e", "/opt/my app/local-wisper-flow"}));
}

// ---- settings app resolution (issue #84 review, round 1) -------------------

namespace {

std::filesystem::path ScratchExeDir(const char* leaf) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                      ("lwf-tray-exe-dir-" + std::to_string(::getpid())) / leaf;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void WriteFile(const std::filesystem::path& path, std::filesystem::perms perms) {
    std::ofstream(path) << "#!/bin/sh\nexit 0\n";
    std::filesystem::permissions(path, perms);
}

const std::filesystem::perms kRunnable = std::filesystem::perms::owner_exec |
                                         std::filesystem::perms::owner_read |
                                         std::filesystem::perms::group_read |
                                         std::filesystem::perms::others_read;

}  // namespace

TEST_CASE("settings app resolves to the daemon binary's sibling before PATH") {
    using lwf::tray::ResolveSettingsApp;
    using lwf::tray::SettingsAppSource;
    // No sibling: the plain name, which the terminal's exec resolves through
    // PATH - the behaviour before the review.
    std::filesystem::path dir = ScratchExeDir("missing");
    auto app = ResolveSettingsApp(dir.string());
    CHECK(app.path == "local-wisper-flow");
    CHECK(app.source == SettingsAppSource::Path);

    // A runnable sibling is an absolute path that needs no PATH lookup.
    const std::filesystem::path sibling = dir / "local-wisper-flow";
    WriteFile(sibling, kRunnable);
    app = ResolveSettingsApp(dir.string());
    CHECK(app.path == sibling.string());
    CHECK(app.source == SettingsAppSource::ExeSibling);

    // A directory named like the binary is not runnable.
    std::filesystem::remove(sibling);
    REQUIRE(std::filesystem::create_directory(sibling));
    app = ResolveSettingsApp(dir.string());
    CHECK(app.path == "local-wisper-flow");
    CHECK(app.source == SettingsAppSource::Path);

    // Neither is a file without an execute bit.
    std::filesystem::remove_all(dir);
    dir = ScratchExeDir("not-executable");
    WriteFile(dir / "local-wisper-flow", std::filesystem::perms::owner_read);
    app = ResolveSettingsApp(dir.string());
    CHECK(app.path == "local-wisper-flow");
    CHECK(app.source == SettingsAppSource::Path);

    // An unknown or relative executable directory never yields a relative
    // path: that would make the launch depend on the daemon's working
    // directory, the very thing the absolute path exists to avoid.
    for (const char* unknown : {"", ".", "build", "./build"}) {
        app = ResolveSettingsApp(unknown);
        CHECK(app.path == "local-wisper-flow");
        CHECK(app.source == SettingsAppSource::Path);
    }
    std::filesystem::remove_all(dir);
}

TEST_CASE("settings command carries the resolved absolute app path verbatim") {
    FakeTerminalEnv env;
    env.Plant("xdg-terminal-exec");
    const std::filesystem::path dir = ScratchExeDir("command");
    WriteFile(dir / "local-wisper-flow", kRunnable);
    const auto app = lwf::tray::ResolveSettingsApp(dir.string());
    const std::vector<std::string> argv = lwf::tray::SettingsCommand(app.path);
    REQUIRE(argv.size() == 2);
    CHECK(argv[0] == "xdg-terminal-exec");
    CHECK(argv[1] == (dir / "local-wisper-flow").string());
    for (const std::string& arg : argv) {
        CHECK_FALSE(HasShellSyntax(arg));
    }
    std::filesystem::remove_all(dir);
}

// ---- integration review nits (issue #84, coder C) --------------------------

namespace {

// A sink that calls back into the tracker it is attached to from inside
// OnTrayState, the way a wrongly written sink would: it mutates the pause
// flag, re-attaches the sink, latches an error and reads Current().
class ReentrantSink final : public TrayStateSink {
public:
    explicit ReentrantSink(TrayStateTracker& tracker) : tracker_(tracker) {}
    void OnTrayState(TraySnapshot snapshot) override {
        ++calls;
        received_state = snapshot.state;
        tracker_.SetDictationEnabled(false);
        tracker_.OnError(ErrorCode::MicLost);
        tracker_.SetSink(nullptr);
        seen_inside = tracker_.Current();
    }

    int calls = 0;
    TrayState received_state = TrayState::Error;
    TraySnapshot seen_inside;  // what Current() answered from inside the delivery

private:
    TrayStateTracker& tracker_;
};

}  // namespace

TEST_CASE("tracker error input is typed: the snapshot detail is the fixed code name") {
    TrayStateTracker tracker;
    tracker.OnError(ErrorCode::MicLost);
    const TraySnapshot snapshot = tracker.Current();
    CHECK(snapshot.state == TrayState::Error);
    CHECK(snapshot.detail == std::string(ToString(ErrorCode::MicLost)));
    CHECK(snapshot.detail == "MicLost");
}

TEST_CASE("a degraded latch is cleared by ClearDegraded and only by it") {
    // The startup verdict is repairable in place (a hotkey that appears on a
    // later reload); an engine error is not.
    TrayStateTracker tracker(nullptr, true);
    tracker.OnDegraded();
    CHECK(tracker.Current().state == TrayState::Error);
    CHECK(tracker.Current().detail == lwf::tray::kDegradedDetail);
    tracker.ClearDegraded();
    CHECK(tracker.Current().state == TrayState::Idle);
    CHECK(tracker.Current().detail.empty());

    tracker.OnError(ErrorCode::SttFailed);
    tracker.ClearDegraded();
    CHECK(tracker.Current().state == TrayState::Error);
    CHECK(tracker.Current().detail == "SttFailed");

    // Clearing with nothing latched is a no-op that emits nothing.
    RecordingSink sink;
    TrayStateTracker quiet(std::shared_ptr<TrayStateSink>(&sink, [](TrayStateSink*) {}));
    quiet.ClearDegraded();
    CHECK(sink.received.size() == 1);  // only the construction-time snapshot
}

TEST_CASE("a sink that re-enters the tracker is dropped instead of deadlocking") {
    // The tracker's mutex is not recursive: before the guard this hung
    // forever on the lock. Every re-entrant mutating call is logged and
    // dropped as a whole, so the tracker keeps exactly the state the sink was
    // given, one snapshot is delivered per change, and a change from outside
    // delivers again. The scenario runs on its own thread so a regression
    // fails on the wait below instead of hanging the suite; the objects are
    // then leaked on purpose, because the stuck thread still uses them.
    // The bound is not a timing assumption: the scenario completes in
    // microseconds, and a deadlock never completes at all.
    auto* tracker = new TrayStateTracker();
    auto* sink = new ReentrantSink(*tracker);
    std::promise<void> finished;
    auto finished_future = finished.get_future();
    std::thread scenario([tracker, sink, &finished] {
        tracker->SetSink(std::shared_ptr<TrayStateSink>(sink, [](TrayStateSink*) {}));
        finished.set_value();
    });
    if (finished_future.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
        scenario.detach();  // joining would hang too; the thread keeps tracker and sink alive
        MESSAGE("the tracker deadlocked on a sink call made from inside OnTrayState");
        CHECK(false);
        return;
    }
    scenario.join();

    // The initial snapshot was delivered once; none of the re-entrant calls
    // took effect, and the read answered the delivered state.
    CHECK(sink->calls == 1);
    CHECK(sink->received_state == TrayState::Idle);
    CHECK(sink->seen_inside.state == TrayState::Idle);
    CHECK(sink->seen_inside.dictation_enabled == true);
    CHECK(sink->seen_inside.detail.empty());
    CHECK(tracker->Current().state == TrayState::Idle);
    CHECK(tracker->Current().dictation_enabled == true);
    CHECK(tracker->Current().detail.empty());

    // A change from outside still delivers: the second snapshot arrives, the
    // re-entrant calls inside it are dropped again, and the tracker stays at
    // the state it delivered.
    tracker->SetDictationEnabled(false);
    CHECK(sink->calls == 2);
    CHECK(sink->received_state == TrayState::Paused);
    CHECK(tracker->Current().state == TrayState::Paused);
    CHECK(tracker->Current().detail.empty());

    tracker->SetSink(nullptr);
    delete tracker;
    delete sink;
}

TEST_CASE("a sink receives the snapshot by value and may keep it") {
    RecordingSink sink;
    {
        TrayStateTracker tracker(std::shared_ptr<TrayStateSink>(&sink, [](TrayStateSink*) {}));
        tracker.OnFsmState(State::CAPTURING);
    }
    REQUIRE(sink.received.size() == 2);
    CHECK(sink.received.back().state == TrayState::Listening);
    CHECK(sink.received.front().state == TrayState::Idle);
}

TEST_CASE("settings command rejects a TERMINAL that names a directory") {
    // access(X_OK) answers yes for a directory (search permission), so the
    // PATH probe alone used to accept one as a terminal emulator.
    FakeTerminalEnv env;
    env.Plant("xdg-terminal-exec-missing");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                      "lwf-tray-dir-terminal";
    std::filesystem::remove_all(dir);
    REQUIRE(std::filesystem::create_directory(dir));
    env.SetTerminal(dir.string());
    CHECK(lwf::tray::SettingsCommand().empty());
    CHECK_FALSE(lwf::process::Exists(dir.string()));
    std::filesystem::remove_all(dir);
}

TEST_CASE("spawn detached starts a child without waiting for it") {
    // A detached child runs after the call returns: touch leaves a file.
    const std::filesystem::path marker = std::filesystem::temp_directory_path() /
                                         "lwf-spawn-detached-marker";
    std::filesystem::remove(marker);
    lwf::process::Command touch;
    touch.executable = "touch";
    touch.args = {marker.string()};
    const auto started = std::chrono::steady_clock::now();
    const lwf::process::RunResult spawned = lwf::process::SpawnDetached(touch);
    CHECK(spawned.launched);
    CHECK(spawned.error.empty());
    bool appeared = false;
    for (int i = 0; i < 200 && !appeared; ++i) {
        appeared = std::filesystem::exists(marker);
        if (!appeared) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    CHECK(appeared);
    std::filesystem::remove(marker);

    // An executable that does not exist is reported, not ignored.
    lwf::process::Command missing;
    missing.executable = "lwf-no-such-binary-for-tests";
    const lwf::process::RunResult failed = lwf::process::SpawnDetached(missing);
    CHECK_FALSE(failed.launched);
    CHECK(failed.error.find("exec failed") != std::string::npos);

    // The call does not wait for a long-running child.
    lwf::process::Command sleep_cmd;
    sleep_cmd.executable = "sleep";
    sleep_cmd.args = {"30"};
    const lwf::process::RunResult sleeping = lwf::process::SpawnDetached(sleep_cmd);
    CHECK(sleeping.launched);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));
}

TEST_CASE("tray_enabled is an additive schema row: Bool, default true, hot_apply") {
    bool found = false;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == "tray_enabled") {
            found = true;
            CHECK(entry.type == SettingsStore::Type::Bool);
            CHECK(entry.default_value == 1.0);
            CHECK(entry.hot_apply == true);
        }
    }
    REQUIRE(found);
}
