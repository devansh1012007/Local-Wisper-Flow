// Setup flow tests (P2-1, FR-02): the skippable-choice parsing contract and
// the hotkey/model menu mapping - Enter keeps the current value (resumable
// re-runs), invalid input asks again, sizes come from the catalog rows.

#include "cli/SetupFlow.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

TEST_CASE("parse choice: empty uses the default, bounds are enforced") {
    CHECK(lwf::cli::setup::ParseChoice("", 1, 3).value() == 1);
    CHECK(lwf::cli::setup::ParseChoice("", 2, 3).value() == 2);
    CHECK(lwf::cli::setup::ParseChoice("1", 1, 3).value() == 1);
    CHECK(lwf::cli::setup::ParseChoice("3", 1, 3).value() == 3);
    CHECK_FALSE(lwf::cli::setup::ParseChoice("4", 1, 3).has_value());
    CHECK_FALSE(lwf::cli::setup::ParseChoice("0", 1, 3).has_value());
    CHECK_FALSE(lwf::cli::setup::ParseChoice("x", 1, 3).has_value());
    CHECK_FALSE(lwf::cli::setup::ParseChoice("-1", 1, 3).has_value());
}

TEST_CASE("hotkey options map to X11 keysyms matching LinuxKeysym names") {
    // XK_Alt_R / XK_Caps_Lock; the display names come from the keysym tables
    // the daemon matches on.
    CHECK(lwf::cli::setup::HotkeyKeysymFor(1) == 0xffea);
    CHECK(lwf::cli::setup::HotkeyKeysymFor(2) == 0xffe5);
    CHECK(lwf::cli::setup::HotkeyKeysymFor(3) == 0);
    CHECK(lwf::cli::setup::HotkeyKeysymFor(99) == 0);
}

TEST_CASE("hotkey choice 3 without a current key is the default, never keysym 0 (R14-6)") {
    // "Keep the current key" is only meaningful with a current key; with none
    // it must fall back to the default option instead of writing 0.
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(3, 0) == 1);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(3, -1) == 1);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(3, 0xffea) == 3);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(1, 0) == 1);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(2, 0xffea) == 2);
    // The effective choice can never map an offered answer to keysym 0.
    CHECK(lwf::cli::setup::HotkeyKeysymFor(lwf::cli::setup::EffectiveHotkeyChoice(3, 0)) != 0);
    // "Keep the current key" with a real current key resolves in the CALLER
    // (Mains.cpp breaks without touching hotkey_keysym), so the pure chain
    // only has to keep the selection at 3 here.
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(3, 0xffe5) == 3);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(2, 0) != 3);
}

namespace {

std::vector<lwf::cli::model::Row> TwoRows() {
    std::vector<lwf::cli::model::Row> rows;
    lwf::cli::model::Row a;
    a.name = "ggml-base.en.bin";
    a.size_bytes = 147964211ull;  // 141 MiB
    a.sha256 = "pin";
    rows.push_back(a);
    lwf::cli::model::Row b;
    b.name = "ggml-small.bin";
    b.size_bytes = 487601967ull;  // 465 MiB
    b.sha256 = "pin2";
    b.installed = true;
    rows.push_back(b);
    return rows;
}

}  // namespace

TEST_CASE("model menu lists catalog names with catalog sizes and a skip option") {
    const auto lines = lwf::cli::setup::ModelMenu(TwoRows());
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].find("1) ggml-base.en.bin (141 MiB)") == 0);
    CHECK(lines[1].find("2) ggml-small.bin (465 MiB)") == 0);
    CHECK(lines[1].find("(already installed)") != std::string::npos);
    CHECK(lines[2].find("9) Skip for now") != std::string::npos);
    // sizes come from the catalog rows, never hard-coded (FR-02 rule)
    CHECK(lines[0].find("147964211") == std::string::npos);
}

TEST_CASE("model choice: default 1, explicit skip, invalid asks again") {
    const auto rows = TwoRows();
    CHECK(lwf::cli::setup::ModelChoiceIndex("", rows) == 0);
    CHECK(lwf::cli::setup::ModelChoiceIndex("2", rows) == 1);
    CHECK(lwf::cli::setup::ModelChoiceIndex("9", rows) == -1);
    CHECK(lwf::cli::setup::ModelChoiceIndex("3", rows) == -2);
    CHECK(lwf::cli::setup::ModelChoiceIndex("banana", rows) == -2);
    CHECK(lwf::cli::setup::ModelChoiceIndex("0", rows) == -2);
}

TEST_CASE("model choice over an empty catalog is invalid - never a silent default (R14-3)") {
    // This is the old setup-spin condition: an empty answer defaults to
    // option 1, which is out of range when the catalog is empty, so the
    // choice loop would re-ask forever on a closed stdin. SetupMain now
    // short-circuits an empty catalog before prompting; this pins why.
    const std::vector<lwf::cli::model::Row> empty;
    CHECK(lwf::cli::setup::ModelChoiceIndex("", empty) == -2);
    CHECK(lwf::cli::setup::ModelChoiceIndex("1", empty) == -2);
    CHECK(lwf::cli::setup::ModelChoiceIndex("9", empty) == -1);
}

TEST_CASE("light-build mic test note is the canonical E-01 catalog one-liner") {
    // The setup's light-build branch of the microphone test step must show
    // the canonical E-01 message (spec 3.4), not an ad-hoc variant.
    CHECK(lwf::cli::setup::MicTestUnavailableNote() ==
          "No speech engine in this build. Install the full package or rebuild with LWF_BUILD_FULL=ON. Next: doctor shows the build flag");
}

TEST_CASE("#30: mic_device missing lines name the configured device and the alternatives") {
    // Setup step 4 refuses to test the session default when the configured
    // mic_device matches no enumerated capture device - the FAIL output must
    // name the configured device and what IS available instead.
    const auto lines =
        lwf::cli::setup::MicDeviceMissingLines("Blue Yeti", {"Built-in Mic", "Webcam Mic"});
    REQUIRE(lines.size() == 5);
    CHECK(lines[0].find("FAIL") != std::string::npos);
    CHECK(lines[0].find("Blue Yeti") != std::string::npos);
    CHECK(lines[0].find("E-10") != std::string::npos);
    CHECK(lines[1].find("available") != std::string::npos);
    CHECK(lines[2] == "  Built-in Mic");
    CHECK(lines[3] == "  Webcam Mic");
    CHECK(lines[4].find("session default") != std::string::npos);

    // No enumerable devices at all: still a FAIL, without a bogus empty list.
    const auto none = lwf::cli::setup::MicDeviceMissingLines("Blue Yeti", {});
    REQUIRE(none.size() == 3);
    CHECK(none[0].find("Blue Yeti") != std::string::npos);
    CHECK(none[1].find("no capture devices") != std::string::npos);
    CHECK(none[2].find("session default") != std::string::npos);
}

// --- Issue #85: setup step 2's press-to-capture --------------------------------

// Review round 1, minor: a capture writes hotkey_ptt and leaves the legacy
// keysym untouched, so "current:" used to keep naming the old key.
TEST_CASE("setup names the chord push-to-talk is bound to right now (#85)") {
    using lwf::cli::setup::CurrentDictationKeyName;
    const std::string path = lwf_test::TempPath("lwf-setup-current");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetInt("hotkey_keysym", 0xffea);
    CHECK(CurrentDictationKeyName(store) == "RightAlt");  // the legacy single key
    store.SetString("hotkey_ptt", "Ctrl+0x4b");
    CHECK(CurrentDictationKeyName(store) == "Ctrl+K");  // the explicit chord wins (#57)
    store.SetString("hotkey_ptt", "F13");
    CHECK(CurrentDictationKeyName(store) == "F13");
    store.SetInt("hotkey_keysym", 0);
    store.SetString("hotkey_ptt", "");
    CHECK(CurrentDictationKeyName(store).empty());
    std::remove(path.c_str());
}

TEST_CASE("setup capture lines: the chord by its key names, keep only on y/yes (#85)") {
    using lwf::cli::setup::AnswerKeepsChord;
    using lwf::cli::setup::CapturedChordLine;
    using lwf::cli::setup::CaptureConflictLines;
    using lwf::cli::setup::ChordTestGrabLine;
    using lwf::cli::setup::ChordTestResultLine;
    namespace rules = lwf::linuxplatform::hotkey;
    CHECK(CapturedChordLine("Ctrl+0x4b", "hotkey_ptt") == "  captured: Ctrl+K (saved as hotkey_ptt)");
    const std::vector<rules::ChordConflict> conflicts = {{"hotkey_cancel", "Ctrl+0x4b"}};
    const std::vector<std::string> warning = CaptureConflictLines("Ctrl+0x4b", conflicts);
    REQUIRE(warning.size() == 2);
    CHECK(warning[0] == "  WARNING: Ctrl+K shadows cancel hotkey (Ctrl+K) - pressing one fires "
                        "the other first");
    CHECK(warning[1] == "  keep it anyway? [y/N]: ");
    // The other binding changed under the capture: the warning still names
    // the chord and asks.
    CHECK(CaptureConflictLines("Ctrl+0x4b", {})[0] ==
          "  WARNING: Ctrl+K shadows  - pressing one fires the other first");

    CHECK(AnswerKeepsChord("y"));
    CHECK(AnswerKeepsChord("Y"));
    CHECK(AnswerKeepsChord(" yes "));
    CHECK(AnswerKeepsChord("Yes"));
    CHECK_FALSE(AnswerKeepsChord("n"));
    CHECK_FALSE(AnswerKeepsChord(""));
    CHECK_FALSE(AnswerKeepsChord("no"));
    CHECK_FALSE(AnswerKeepsChord("keep"));
    CHECK_FALSE(AnswerKeepsChord("y maybe"));
    CHECK_FALSE(AnswerKeepsChord(std::nullopt));  // closed stdin

    CHECK(ChordTestGrabLine(*rules::ParseTestReply("ok: testing grabbed")) == "grabbed and ready");
    CHECK(ChordTestGrabLine(*rules::ParseTestReply("ok: testing conflict Super_L")) ==
          "conflicts with another app on Super_L");
    CHECK(ChordTestGrabLine(*rules::ParseTestReply("ok: testing notgrabbed")) ==
          "not grabbed (another app may own it, or the layout lacks the key)");
    CHECK(ChordTestResultLine(rules::TestReplyKind::Fired) == "  test: the chord fired");
    CHECK(ChordTestResultLine(rules::TestReplyKind::NotSeen) ==
          "  test: the chord was not seen - it is saved; press it within seconds of starting the "
          "test, or try again");
    CHECK(ChordTestResultLine(rules::TestReplyKind::Testing).empty());
    CHECK(ChordTestResultLine(rules::TestReplyKind::Waiting).empty());
}

// The flow against a REAL trigger socket (ScopedRuntime, trigger::Server,
// trigger::Send) and the real learn.status writer, with the daemon's part
// scripted: learn-hotkey is answered through learn.status like the daemon
// does, and test-hotkey is answered by the pure AnswerChordTest with a
// complete grab state (exactly what the daemon's resolver decides on).
namespace {

class ScopedRuntime {
public:
    ScopedRuntime() {
        dir_ = (std::filesystem::temp_directory_path() /
                ("lwf_setup_" + std::to_string(::getpid()) + "_" + std::to_string(++counter_)))
                   .string();
        std::filesystem::create_directories(dir_);
        old_xdg_ = std::getenv("XDG_RUNTIME_DIR");
        lwf_test::SetEnv("XDG_RUNTIME_DIR", dir_.c_str());
    }
    ~ScopedRuntime() {
        if (old_xdg_ == nullptr) {
            lwf_test::UnsetEnv("XDG_RUNTIME_DIR");
        } else {
            lwf_test::SetEnv("XDG_RUNTIME_DIR", old_xdg_);
        }
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    const std::string& dir() const { return dir_; }

private:
    static int counter_;
    std::string dir_;
    const char* old_xdg_ = nullptr;
};
int ScopedRuntime::counter_ = 0;

// The scripted daemon: one learn outcome written through learn.status when
// the learn-hotkey command is drained (a captured chord is saved into
// config.json first, as the daemon does), and test-hotkey answered by the
// pure resolver decision with a complete grab state.
class ScriptedDaemon {
public:
    ScriptedDaemon(ScopedRuntime& runtime, const std::string& config_path)
        : config_path_(config_path), status_path_(runtime.dir() + "/learn.status") {
        REQUIRE(server_.Start());
        server_.SetResolver([&](lwf::cli::trigger::Command command, const std::string& key)
                                -> std::optional<std::string> {
            if (command != lwf::cli::trigger::Command::TestHotkey) {
                return std::nullopt;
            }
            ++test_requests_;
            if (test_requests_ == 1 && !first_test_reply_.empty()) {
                return first_test_reply_;  // a daemon outside the vocabulary
            }
            const std::optional<BindingRole> role =
                lwf::linuxplatform::hotkey::RoleForChordKey(key);
            if (!role.has_value()) {
                return std::string("err: unknown key");
            }
            if (test_requests_ >= 2 && !result_reply_.empty()) {
                return result_reply_;
            }
            return lwf::linuxplatform::hotkey::AnswerChordTest(
                       session_, *role, lwf::linuxplatform::SteadyNowMs(), complete_)
                .reply;
        });
        stop_ = false;
        loop_ = std::thread([this] { Loop(); });
    }
    ~ScriptedDaemon() {
        stop_.store(true);
        loop_.join();
        server_.Stop();
    }
    ScriptedDaemon(const ScriptedDaemon&) = delete;
    ScriptedDaemon& operator=(const ScriptedDaemon&) = delete;

    // What the daemon does with the learn request: the outcome it publishes
    // (a captured chord is saved under hotkey_ptt first, like the daemon).
    void OnLearn(lwf::linuxplatform::LearnOutcome outcome, std::string detail) {
        learn_outcome_ = outcome;
        learn_detail_ = std::move(detail);
    }
    // The first test-hotkey reply, verbatim, when it should not be the
    // resolver's ("ok: test-hotkey queued" from an older daemon, "" = none).
    void FirstTestReply(std::string reply) { first_test_reply_ = std::move(reply); }
    // Every later test-hotkey reply ("" = the resolver's own "waiting").
    void ResultReply(std::string reply) { result_reply_ = std::move(reply); }
    int test_requests() const { return test_requests_; }
    lwf::cli::trigger::Command drained_command() const { return drained_command_; }
    const std::string& drained_argument() const { return drained_argument_; }
    bool status_written() const { return status_written_; }
    bool captured_saved() const { return captured_saved_; }

private:
    void Loop() {
        while (!stop_.load()) {
            lwf::cli::trigger::Command command = lwf::cli::trigger::Command::Toggle;
            std::string argument;
            if (server_.PollCommand(command, argument)) {
                drained_command_ = command;
                drained_argument_ = argument;
                if (learn_outcome_ == lwf::linuxplatform::LearnOutcome::Captured) {
                    SettingsStore store(config_path_);
                    store.Load();
                    store.SetString("hotkey_ptt", learn_detail_);
                    captured_saved_ = store.Save();
                }
                status_written_ = lwf::linuxplatform::WriteLearnStatus(
                    status_path_, {lwf::linuxplatform::SteadyNowMs(), learn_outcome_, learn_detail_});
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    std::string config_path_;
    std::string status_path_;
    lwf::cli::trigger::Server server_;
    lwf::linuxplatform::hotkey::ChordTestSession session_;
    // Every planned variant installed: the grab state the daemon's GrabsFor
    // would report for a chord it owns.
    lwf::linuxplatform::hotkey::GrabCoverage complete_ =
        lwf::linuxplatform::hotkey::CoverageOfGrabs({{45, 0x04, "x", 0x4b}},
                                                    {{45, 0x04, "x", 0x4b}});
    std::atomic<bool> stop_{false};
    std::thread loop_;
    lwf::linuxplatform::LearnOutcome learn_outcome_ = lwf::linuxplatform::LearnOutcome::Ended;
    std::string learn_detail_;
    std::string first_test_reply_;
    std::string result_reply_;
    int test_requests_ = 0;
    lwf::cli::trigger::Command drained_command_ = lwf::cli::trigger::Command::Toggle;
    std::string drained_argument_;
    bool status_written_ = false;
    bool captured_saved_ = false;
};

// The setup flow's seams around the scripted daemon; the printed lines are
// collected, the user's answer and the save are scripted.
struct CaptureRun {
    explicit CaptureRun(ScopedRuntime& runtime)
        : config_path(runtime.dir() + "/config.json"), config(config_path) {
        seams.send = [](lwf::cli::trigger::Command command, const std::string& argument, int ms) {
            return lwf::cli::trigger::Send(command, argument, ms);
        };
        seams.now = [] { return lwf::linuxplatform::SteadyNowMs(); };
        seams.read_status = [path = runtime.dir() + "/learn.status"] {
            return lwf::linuxplatform::ReadLearnStatus(path);
        };
        seams.read_line = [this] { return answer; };
        seams.print = [this](const std::string& line) { lines.push_back(line); };
        seams.wait = [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); };
        seams.save_and_reload = [this](ConfigManager& config, const std::string& key,
                                       const std::string& label) {
            config.Reload();
            config.Store().SetString(key, label);
            saved_keys.emplace_back(key, label);
            return config.Save() && save_succeeds;
        };
    }
    int Run() { return lwf::cli::setup::RunDictationKeyCapture(seams, config); }
    bool HasLine(const std::string& line) const {
        return std::find(lines.begin(), lines.end(), line) != lines.end();
    }
    std::string config_path;
    ConfigManager config;
    lwf::cli::setup::CaptureSeams seams;
    std::vector<std::string> lines;
    std::optional<std::string> answer;
    bool save_succeeds = true;
    std::vector<std::pair<std::string, std::string>> saved_keys;
};

}  // namespace

TEST_CASE("setup capture: a captured chord is shown by its key names and tested (#85)") {
    ScopedRuntime runtime;
    CaptureRun run(runtime);
    ScriptedDaemon daemon(runtime, run.config_path);
    daemon.OnLearn(lwf::linuxplatform::LearnOutcome::Captured, "Ctrl+0x4b");
    daemon.ResultReply("ok: notseen");  // nobody pressed the chord
    CHECK(run.Run() == 0);
    CHECK(daemon.test_requests() == 2);
    CHECK(run.HasLine("  press the new chord now (Esc cancels; auto-cancels after 10 s)..."));
    CHECK(run.HasLine("  captured: Ctrl+K (saved as hotkey_ptt)"));
    CHECK(run.HasLine("  test: grabbed and ready - press the chord now (5 s)..."));
    CHECK(run.HasLine("  test: the chord fired") == false);  // nothing was pressed: not seen
    CHECK(run.HasLine("  test: the chord was not seen - it is saved; press it within seconds of "
                      "starting the test, or try again"));
    // The stored form is the daemon's; the setup process re-read it.
    run.config.Reload();
    CHECK(run.config.Store().GetString("hotkey_ptt") == "Ctrl+0x4b");
    CHECK(run.saved_keys.empty());  // the daemon saved the capture, not setup
    // The daemon side: one learn request for the push-to-talk key, answered
    // through learn.status after the chord was saved.
    CHECK(daemon.drained_command() == lwf::cli::trigger::Command::LearnHotkey);
    CHECK(daemon.drained_argument() == "hotkey_ptt");
    CHECK(daemon.captured_saved());
    CHECK(daemon.status_written());
}

TEST_CASE("setup capture: a conflicting chord is kept only on y, then saved by setup (#85)") {
    ScopedRuntime runtime;
    {
        SettingsStore seed(runtime.dir() + "/config.json");
        seed.Load();
        seed.SetString("hotkey_ptt", "F13");
        seed.SetString("hotkey_cancel", "Ctrl+0x4b");
        REQUIRE(seed.Save());
    }
    SUBCASE("n keeps the previous chord") {
        CaptureRun run(runtime);
        run.answer = "n";
        {
            ScriptedDaemon daemon(runtime, run.config_path);
            daemon.OnLearn(lwf::linuxplatform::LearnOutcome::Conflict, "Ctrl+0x4b");
            CHECK(run.Run() == 0);
        }
        CHECK(run.HasLine("  WARNING: Ctrl+K shadows cancel hotkey (Ctrl+K) - pressing one fires "
                          "the other first"));
        CHECK(run.HasLine("  keep it anyway? [y/N]: "));
        CHECK(run.HasLine("  cancelled - the previous chord stays"));
        CHECK(run.lines.size() == 4);  // prompt, warning, question, cancelled: no test ran
        CHECK(run.saved_keys.empty());
        run.config.Reload();
        CHECK(run.config.Store().GetString("hotkey_ptt") == "F13");
    }
    SUBCASE("y saves the stored form and runs the test") {
        CaptureRun run(runtime);
        run.answer = " Y ";
        {
            ScriptedDaemon daemon(runtime, run.config_path);
            daemon.OnLearn(lwf::linuxplatform::LearnOutcome::Conflict, "Ctrl+0x4b");
            CHECK(run.Run() == 0);
        }
        REQUIRE(run.saved_keys.size() == 1);
        CHECK(run.saved_keys[0].first == "hotkey_ptt");
        CHECK(run.saved_keys[0].second == "Ctrl+0x4b");  // the stored text, not "Ctrl+K"
        CHECK(run.HasLine("  captured: Ctrl+K (saved as hotkey_ptt)"));
        CHECK(run.HasLine("  test: grabbed and ready - press the chord now (5 s)..."));
        run.config.Reload();
        CHECK(run.config.Store().GetString("hotkey_ptt") == "Ctrl+0x4b");
        CHECK(run.config.Store().GetString("hotkey_cancel") == "Ctrl+0x4b");
    }
    SUBCASE("a failed save of a kept chord fails setup (R14-5)") {
        CaptureRun run(runtime);
        run.answer = "y";
        run.save_succeeds = false;
        {
            ScriptedDaemon daemon(runtime, run.config_path);
            daemon.OnLearn(lwf::linuxplatform::LearnOutcome::Conflict, "Ctrl+0x4b");
            CHECK(run.Run() == 1);
        }
    }
}

TEST_CASE("setup capture: refusals and older daemons are reported, nothing is written (#85)") {
    ScopedRuntime runtime;
    SUBCASE("the daemon ignores the request (an unknown key is refused by its gate)") {
        CaptureRun run(runtime);
        {
            ScriptedDaemon daemon(runtime, run.config_path);
            daemon.OnLearn(lwf::linuxplatform::LearnOutcome::Ignored, "unknown chord key");
            CHECK(run.Run() == 0);
        }
        CHECK(run.HasLine("  hotkey capture failed: unknown chord key"));
        CHECK(run.lines.size() == 2);
    }
    SUBCASE("no daemon is listening") {
        CaptureRun run(runtime);
        CHECK(run.Run() == 0);
        REQUIRE(run.lines.size() == 1);
        CHECK(run.lines[0].find("  hotkey capture failed: ") == 0);
    }
    SUBCASE("an older daemon answers test-hotkey outside the vocabulary") {
        CaptureRun run(runtime);
        {
            ScriptedDaemon daemon(runtime, run.config_path);
            daemon.OnLearn(lwf::linuxplatform::LearnOutcome::Captured, "Ctrl+0x4b");
            daemon.FirstTestReply("ok: test-hotkey queued");
            CHECK(run.Run() == 0);
        }
        CHECK(run.HasLine("  captured: Ctrl+K (saved as hotkey_ptt)"));
        CHECK(run.HasLine("  chord test failed: ok: test-hotkey queued"));
    }
}
