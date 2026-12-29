// Issue #82: automatic paste on Wayland - the half that needs neither Xlib
// nor a session bus. The config key's vocabulary and defaults, the reload
// scope and the TUI row, the paste chord as both backends spell it, the
// ydotool command line and socket lookup, the injector's backend selection
// (manual touches nothing, a failing automatic backend is the manual
// outcome) and the doctor row. The portal state machine and the stand-in
// portal on a private bus live in tests/test_linux_portal_paste.cpp.

#include <doctest/doctest.h>
#include "test_env.h"

#include "cli/Doctor.h"
#include "core/Log.h"
#include "core/SettingsStore.h"
#include "os/LinuxNotifier.h"
#include "os/LinuxReloadScope.h"
#include "os/LinuxTextInjector.h"
#include "os/LinuxWaylandPaste.h"
#include "ui/tui/SettingsMenuModel.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

using lwf::process::Command;
using lwf::process::RunResult;
using lwf::waylandpaste::Backend;
using lwf::waylandpaste::ParsedBackend;

namespace {

// Debug lines reach the log ring only at Debug level (the default is
// Info); restored to the default when the scope ends.
class DebugLogScope {
public:
    DebugLogScope() { lwf::Log::SetLevel(lwf::LogLevel::Debug); }
    ~DebugLogScope() { lwf::Log::SetLevel(lwf::LogLevel::Info); }
};

// Scoped environment override helper.
class EnvOverride {
public:
    EnvOverride(const std::string& name, const std::string& value) : name_(name) {
        const char* old = std::getenv(name.c_str());
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::SetEnv(name_.c_str(), value.c_str());
    }
    ~EnvOverride() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

// Unsets a variable for its scope.
class EnvUnset {
public:
    explicit EnvUnset(const std::string& name) : name_(name) {
        const char* old = std::getenv(name.c_str());
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::UnsetEnv(name_.c_str());
    }
    ~EnvUnset() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        }
    }

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

// Forces the Wayland session for the injector (LWF_INJECT_MODE).
class WaylandSession {
public:
    WaylandSession() : mode("LWF_INJECT_MODE", "wayland") {}
    WaylandSession(const WaylandSession&) = delete;
    WaylandSession& operator=(const WaylandSession&) = delete;

private:
    EnvOverride mode;
};

// A PATH pointing at a pid-scoped temp dir where tests plant fake tools.
class FakePath {
public:
    FakePath()
        : dir_(std::filesystem::temp_directory_path() /
              ("lwf-wayland-paste-bin-" + std::to_string(::getpid()))) {
        std::filesystem::create_directories(dir_);
        old_path_ = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
        lwf_test::SetEnv("PATH", dir_.c_str());
    }
    ~FakePath() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        lwf_test::SetEnv("PATH", old_path_.c_str());
    }
    FakePath(const FakePath&) = delete;
    FakePath& operator=(const FakePath&) = delete;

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

private:
    std::filesystem::path dir_;
    std::string old_path_;
};

// A simulated clipboard behind the injectable runner, as in
// test_linux_injector.cpp, that also answers ydotool commands from scripted
// results and records every command it saw.
struct ClipboardHarness {
    mutable std::mutex mutex;
    std::vector<Command> commands;      // every command, in order
    std::vector<std::string> copy_stdins;
    std::string content = "user's old text";
    std::string targets = "TARGETS\nTIMESTAMP\nMULTIPLE\nUTF8_STRING\ntext/plain;charset=utf-8";
    bool empty_clipboard = true;        // a fresh clipboard: no previous text
    // What the tool prints for an empty clipboard: wl-paste's wording by
    // default, xclip's for the X11 session.
    std::string empty_diagnostic = "Error: no selection";
    // What the fake ydotool answers.
    std::string help_output;            // stdout+stderr of `ydotool key --help`
    int help_exit = 0;
    int chord_exit = 0;
    bool chord_launched = true;
    bool chord_timed_out = false;

    bool saw_copy_of(const std::string& payload) const {
        std::lock_guard<std::mutex> lock(mutex);
        return std::find(copy_stdins.begin(), copy_stdins.end(), payload) != copy_stdins.end();
    }

    std::size_t count_of(const std::string& executable) const {
        std::lock_guard<std::mutex> lock(mutex);
        std::size_t count = 0;
        for (const Command& command : commands) {
            count += command.executable == executable ? 1 : 0;
        }
        return count;
    }

    std::vector<Command> calls() const {
        std::lock_guard<std::mutex> lock(mutex);
        return commands;
    }

    lwf::process::Runner runner() {
        return [this](const Command& command, const std::string& stdin_data, int) {
            std::lock_guard<std::mutex> lock(mutex);
            commands.push_back(command);
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            if (command.executable == lwf::waylandpaste::kYdotoolBinary) {
                if (command.args == lwf::waylandpaste::YdotoolKeyHelpArgs()) {
                    result.output = help_output;
                    result.exit_code = help_exit;
                } else {
                    result.launched = chord_launched;
                    result.exit_code = chord_exit;
                    result.timed_out = chord_timed_out;
                    if (!chord_launched) {
                        result.error = "fork failed";
                    }
                }
                return result;
            }
            bool is_target_list = false;
            bool is_readback = false;
            for (const std::string& arg : command.args) {
                is_target_list |= arg == "--list-types" || arg == "TARGETS";
                is_readback |= arg == "-o" || arg == "--output" || arg == "--no-newline";
            }
            if (is_target_list) {
                if (empty_clipboard) {
                    result.exit_code = 1;
                    result.output = empty_diagnostic;
                } else {
                    result.output = targets;
                }
            } else if (is_readback) {
                result.output = content;
            } else {
                copy_stdins.push_back(stdin_data);
                content = stdin_data;
            }
            return result;
        };
    }
};

// Records every toast the injector posts.
class NotifierRecorder {
public:
    lwf::process::Runner runner() {
        return [this](const Command& command, const std::string&, int) {
            std::lock_guard<std::mutex> lock(mutex_);
            calls_.push_back(command);
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            return result;
        };
    }

    std::vector<Command> calls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<Command> calls_;
};

// A real unix socket file at `path` (its directory must exist), removed
// with the object.
class ScratchSocket {
public:
    explicit ScratchSocket(const std::string& path) : path_(path) {
        fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        REQUIRE(fd_ >= 0);
        ::unlink(path_.c_str());
        sockaddr_un address {};
        address.sun_family = AF_UNIX;
        std::snprintf(address.sun_path, sizeof(address.sun_path), "%s", path_.c_str());
        REQUIRE(::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    }
    ~ScratchSocket() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        ::unlink(path_.c_str());
    }
    ScratchSocket(const ScratchSocket&) = delete;
    ScratchSocket& operator=(const ScratchSocket&) = delete;
    const std::string& path() const { return path_; }

private:
    std::string path_;
    int fd_ = -1;
};

// A pid-scoped scratch directory, removed with the object.
class ScratchDir {
public:
    explicit ScratchDir(const std::string& name)
        : dir_(std::filesystem::temp_directory_path() /
               ("lwf-wayland-paste-" + lwf_test::PidToken() + "-" + name)) {
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
    }
    ~ScratchDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    std::filesystem::path path(const std::string& name) const { return dir_ / name; }

private:
    std::filesystem::path dir_;
};

// A config path in a pid-scoped scratch directory (the caller removes the
// file when done, as the other store tests do).
std::string ScratchConfig(const char* name) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                      ("lwf-wayland-paste-cfg-" + lwf_test::PidToken());
    std::filesystem::create_directories(dir);
    return (dir / (std::string(name) + ".json")).string();
}

std::vector<std::string> Args(const std::vector<std::string>& args) {
    return args;
}

const lwf::cli::CheckResult* FindRow(const std::vector<lwf::cli::CheckResult>& rows,
                                     const std::string& name) {
    for (const lwf::cli::CheckResult& row : rows) {
        if (row.name == name) {
            return &row;
        }
    }
    return nullptr;
}

lwf::cli::DoctorInputs WaylandDoctorInputs() {
    lwf::cli::DoctorInputs in;
    in.session = lwf::linuxplatform::Session::Wayland;
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = true;
    in.data_dir_mode = "0700";
    in.wayland_paste_backend = lwf::waylandpaste::kManualValue;
    // The required rows pass, so AllRequiredPass says something about the
    // advisory wayland paste row.
    in.build_has_engine = true;
    in.model_path = "/data/models/ggml-base.en.bin";
    in.model_exists = true;
    return in;
}

// The log lines logged after the most recent `marker` line.
std::vector<std::string> LinesSince(const std::string& marker) {
    const std::vector<std::string> all = lwf::Log::RecentLines(512);
    std::size_t found = all.size();
    for (std::size_t i = all.size(); i > 0; --i) {
        if (all[i - 1].find(marker) != std::string::npos) {
            found = i - 1;
            break;
        }
    }
    if (found == all.size()) {
        return all;
    }
    return std::vector<std::string>(all.begin() + static_cast<std::ptrdiff_t>(found) + 1, all.end());
}

std::size_t CountLinesContaining(const std::vector<std::string>& lines, const std::string& text) {
    std::size_t count = 0;
    for (const std::string& line : lines) {
        count += line.find(text) != std::string::npos ? 1 : 0;
    }
    return count;
}

}  // namespace

// ---- vocabulary and defaults ----------------------------------------------

TEST_CASE("wayland_paste_backend is an additive schema row: String, default manual, hot_apply") {
    bool found = false;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == lwf::waylandpaste::kConfigKey) {
            found = true;
            CHECK(entry.type == SettingsStore::Type::String);
            CHECK(std::string(entry.default_string) == lwf::waylandpaste::kManualValue);
            CHECK(entry.hot_apply == true);
        }
    }
    REQUIRE(found);
}

TEST_CASE("a config without wayland_paste_backend reads manual, and a written value round-trips") {
    const std::string path = ScratchConfig("default");
    std::remove(path.c_str());
    {
        SettingsStore store(path);
        CHECK(store.GetString(lwf::waylandpaste::kConfigKey) == lwf::waylandpaste::kManualValue);
        CHECK(lwf::waylandpaste::ParseBackend(store.GetString(lwf::waylandpaste::kConfigKey))
                  .backend == Backend::Manual);
        store.SetString(lwf::waylandpaste::kConfigKey, lwf::waylandpaste::kPortalValue);
        REQUIRE(store.Save());
    }
    {
        SettingsStore store(path);
        CHECK(store.GetString(lwf::waylandpaste::kConfigKey) == lwf::waylandpaste::kPortalValue);
        CHECK(lwf::waylandpaste::ParseBackend(store.GetString(lwf::waylandpaste::kConfigKey))
                  .backend == Backend::Portal);
    }
    std::remove(path.c_str());
}

TEST_CASE("the wayland paste vocabulary is exactly manual, portal and ydotool") {
    CHECK(lwf::waylandpaste::ParseBackend("").backend == Backend::Manual);
    CHECK(lwf::waylandpaste::ParseBackend("").known);
    CHECK(lwf::waylandpaste::ParseBackend(lwf::waylandpaste::kManualValue).backend ==
          Backend::Manual);
    CHECK(lwf::waylandpaste::ParseBackend(lwf::waylandpaste::kPortalValue).backend ==
          Backend::Portal);
    CHECK(lwf::waylandpaste::ParseBackend(lwf::waylandpaste::kYdotoolValue).backend ==
          Backend::Ydotool);
    // The spellings are exact: case, spacing and near-misses are unknown
    // and read as manual with known=false, so the daemon can warn.
    for (const char* value : {"Manual", "PORTAL", "ydoTool", " portal", "portal ", "auto",
                              "wtype", "1", "true"}) {
        CAPTURE(value);
        const ParsedBackend parsed = lwf::waylandpaste::ParseBackend(value);
        CHECK(parsed.backend == Backend::Manual);
        CHECK_FALSE(parsed.known);
    }
    // Every backend prints back as its config spelling.
    CHECK(std::string(lwf::waylandpaste::ToString(Backend::Manual)) ==
          lwf::waylandpaste::kManualValue);
    CHECK(std::string(lwf::waylandpaste::ToString(Backend::Portal)) ==
          lwf::waylandpaste::kPortalValue);
    CHECK(std::string(lwf::waylandpaste::ToString(Backend::Ydotool)) ==
          lwf::waylandpaste::kYdotoolValue);
}

TEST_CASE("wayland_paste_backend is a live key of the reload scope") {
    const std::string path = ScratchConfig("reload");
    std::remove(path.c_str());
    SettingsStore store(path);
    REQUIRE(store.IsHotApply(lwf::waylandpaste::kConfigKey));
    // The daemon's own call shape: every schema key, partitioned by the
    // hot_apply flag - the key must land on the live side, exactly once.
    std::vector<std::string> keys;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        keys.emplace_back(entry.key);
    }
    const lwf::linuxplatform::ReloadScope scope =
        lwf::linuxplatform::FormatReloadScope(keys, store);
    const std::string key = lwf::waylandpaste::kConfigKey;
    CHECK(CountLinesContaining({scope.live_text}, key) == 1);
    CHECK(scope.restart_only_text.find(key) == std::string::npos);
    std::remove(path.c_str());
}

TEST_CASE("the settings TUI lists wayland paste backend under Linux daemon as applying now") {
    const std::string path = ScratchConfig("tui");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);
    const auto groups = model.group_names();
    REQUIRE(std::find(groups.begin(), groups.end(), "Linux daemon") != groups.end());
    const int group = static_cast<int>(std::find(groups.begin(), groups.end(), "Linux daemon") -
                                       groups.begin());
    SettingsMenuModel walker(store);
    for (int step = 0; step < group; ++step) {
        walker.Apply(SettingsMenuModel::Action::Down);
    }
    walker.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(walker.page() == SettingsMenuModel::Page::Items);
    int found = 0;
    for (const auto& row : walker.item_rows()) {
        if (row.key == lwf::waylandpaste::kConfigKey) {
            ++found;
            CHECK(row.linux_applies_now);
            CHECK(row.label == "Wayland Paste Backend");
        }
    }
    CHECK(found == 1);
    std::remove(path.c_str());
}

// ---- the chord -------------------------------------------------------------

TEST_CASE("the paste chord is Ctrl down, V down, V up, Ctrl up with X keysyms") {
    const std::vector<lwf::waylandpaste::ChordKey>& chord = lwf::waylandpaste::PasteChord();
    REQUIRE(chord.size() == 4);
    // keysymdef.h: XK_Control_L = 0xffe3, XK_v = 0x0076.
    CHECK(chord[0].keysym == 0xffe3);
    CHECK(chord[0].state == 1);
    CHECK(chord[1].keysym == 0x76);
    CHECK(chord[1].state == 1);
    CHECK(chord[2].keysym == 0x76);
    CHECK(chord[2].state == 0);
    CHECK(chord[3].keysym == 0xffe3);
    CHECK(chord[3].state == 0);
}

// ---- ydotool ---------------------------------------------------------------

TEST_CASE("the ydotool command line is key with the evdev Ctrl+V pairs and nothing else") {
    // KEY_LEFTCTRL = 29 and KEY_V = 47 (linux/input-event-codes.h); the
    // pairs are keycode:pressed in the chord's order. No shell, no options:
    // the text never appears in argv.
    const std::vector<std::string> expected = {"key", "29:1", "47:1", "47:0", "29:0"};
    CHECK(lwf::waylandpaste::YdotoolKeyArgs() == expected);
    CHECK(lwf::waylandpaste::YdotoolKeyHelpArgs() == std::vector<std::string>{"key", "--help"});
    CHECK(std::string(lwf::waylandpaste::kYdotoolBinary) == "ydotool");
}

TEST_CASE("the ydotool help probe tells the 1.0 keycode syntax from the 0.1 key names") {
    // ydotool 1.0, Client/tool_key.c show_help().
    const std::string v1_help =
        "Usage: key [OPTION]... [KEYCODES]...\n"
        "Emit key events.\n\n"
        "Options:\n"
        "  -d, --key-delay=N          Delay N milliseconds between key events\n"
        "  -h, --help                 Display this help and exit\n\n"
        "Syntax: <keycode>:<pressed>\n"
        "e.g. 28:1 28:0 means pressing on the Enter button on a standard US keyboard.\n";
    // ydotool 0.1.8, Tools/Key/Key.cpp ShowHelp().
    const std::string v0_help =
        "Usage: key [--delay <ms>] [--key-delay <ms>] [--repeat <times>] "
        "[--repeat-delay <ms>] <key sequence> ...\n"
        "Each key sequence can be any number of modifiers and keys, separated by plus (+)\n"
        "For example: alt+r Alt+F4 CTRL+alt+f3 aLT+1+2+3 ctrl+Backspace \n";
    CHECK(lwf::waylandpaste::HelpNamesKeycodeSyntax(v1_help));
    CHECK_FALSE(lwf::waylandpaste::HelpNamesKeycodeSyntax(v0_help));
    CHECK_FALSE(lwf::waylandpaste::HelpNamesKeycodeSyntax(""));
    CHECK_FALSE(lwf::waylandpaste::HelpNamesKeycodeSyntax("ydotool: key: error: no matching keycode"));
}

TEST_CASE("ydotool socket candidates follow ydotool's own lookup order") {
    // With both environment values: the override, the runtime-dir socket,
    // then the two fixed paths.
    const std::vector<std::string> full = lwf::waylandpaste::YdotoolSocketCandidates(
        "/run/user/1000/custom.sock", "/run/user/1000");
    REQUIRE(full.size() == 4);
    CHECK(full[0] == "/run/user/1000/custom.sock");
    CHECK(full[1] == "/run/user/1000/.ydotool_socket");
    CHECK(full[2] == "/run/ydotoold/socket");
    CHECK(full[3] == "/tmp/.ydotool_socket");
    // Without them the fixed paths remain, in the same order.
    const std::vector<std::string> bare = lwf::waylandpaste::YdotoolSocketCandidates("", "");
    REQUIRE(bare.size() == 2);
    CHECK(bare[0] == "/run/ydotoold/socket");
    CHECK(bare[1] == "/tmp/.ydotool_socket");
    // Relative values would depend on the working directory: not probed.
    const std::vector<std::string> relative =
        lwf::waylandpaste::YdotoolSocketCandidates("relative.sock", "runtime");
    CHECK(relative.size() == 2);
    CHECK(lwf::waylandpaste::FindYdotoolSocket("relative.sock", "runtime").empty());
}

TEST_CASE("a ydotoold socket is found through the override and the runtime dir, a file is not a socket") {
    ScratchDir scratch("sockets");
    // $YDOTOOL_SOCKET names the socket directly.
    const std::string override_path = scratch.path("custom.sock").string();
    {
        ScratchSocket override_socket(override_path);
        CHECK(lwf::waylandpaste::FindYdotoolSocket(override_path, "") == override_path);
    }
    // $XDG_RUNTIME_DIR: the candidate is <dir>/.ydotool_socket.
    const std::filesystem::path runtime_dir = scratch.path("runtime");
    std::filesystem::create_directories(runtime_dir);
    const std::string runtime_path = (runtime_dir / ".ydotool_socket").string();
    {
        ScratchSocket runtime_socket(runtime_path);
        CHECK(lwf::waylandpaste::FindYdotoolSocket("", runtime_dir.string()) == runtime_path);
    }
    // A regular file at a candidate path is not a socket, and a missing
    // path is simply not there.
    const std::filesystem::path plain = scratch.path("plain.sock");
    std::ofstream(plain) << "not a socket";
    CHECK(lwf::waylandpaste::FindYdotoolSocket(plain.string(), "").empty());
    CHECK(lwf::waylandpaste::FindYdotoolSocket(scratch.path("missing.sock").string(), "").empty());
}

// ---- injector: backend selection ------------------------------------------

TEST_CASE("the manual wayland backend touches neither ydotool nor the bus and stays the old outcome") {
    ClipboardHarness clip;
    clip.empty_clipboard = false;  // a previous text: the restore notice path runs
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());
    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    injector.SetNotifier(&notifier);
    WaylandSession session;
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");
    path.Plant("ydotool");  // present: the manual backend must still not run it

    injector.InjectText("dictated text");
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
    // Only the clipboard tools ran: the format inspection, the readback of
    // the previous text (there is one in this case) and the copy.
    const std::vector<Command> calls = clip.calls();
    REQUIRE(calls.size() == 3);
    CHECK(calls[0].executable == "wl-paste");
    CHECK(calls[0].args == Args({"--list-types"}));
    CHECK(calls[1].executable == "wl-paste");
    CHECK(calls[1].args == Args({"--no-newline"}));
    CHECK(calls[2].executable == "wl-copy");
    CHECK(calls[2].args == Args({"--type", "text/plain;charset=utf-8"}));
    CHECK(clip.count_of(lwf::waylandpaste::kYdotoolBinary) == 0);
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    CHECK(recorder.calls().size() == 1);
    const std::vector<std::string> args = recorder.calls()[0].args;
    CHECK(std::find(args.begin(), args.end(), "Dictation ready") != args.end());
    CHECK(std::find(args.begin(), args.end(), "Press Ctrl+V to paste") != args.end());
}

TEST_CASE("an automatic backend is never used on an X11 session") {
    ClipboardHarness clip;
    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    EnvOverride x11("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");
    path.Plant("ydotool");
    clip.empty_diagnostic = "xclip: Error: target TARGETS not available";
    injector.SetWaylandPasteBackend(Backend::Ydotool);
    injector.InjectText("x11 text");
    // lwf_tests has no XTest, so X11 lands on the clipboard path too - but
    // the Wayland backends stay out of it.
    CHECK(clip.count_of(lwf::waylandpaste::kYdotoolBinary) == 0);
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
}

TEST_CASE("ydotool without the binary or without the daemon socket falls back to manual with one warning") {
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());
    const std::string marker = "wayland-paste-test-marker-" + lwf_test::PidToken();
    {
        ClipboardHarness clip;
        clip.help_output = "Usage: key [OPTION]... [KEYCODES]...";
        LinuxTextInjector injector;
        injector.SetRunner(clip.runner());
        injector.SetNotifier(&notifier);
        WaylandSession session;
        FakePath path;
        path.Plant("wl-copy");
        path.Plant("wl-paste");
        path.Plant("notify-send");
        // No ydotool on PATH: the chord is never attempted.
        injector.SetWaylandPasteBackend(Backend::Ydotool);
        lwf::Log::Info(marker);
        injector.InjectText("first");
        CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
        CHECK(clip.count_of(lwf::waylandpaste::kYdotoolBinary) == 0);
        CHECK(clip.saw_copy_of("first"));
        // A second dictation does not repeat the warning.
        injector.InjectText("second");
        CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
        const std::vector<std::string> lines = LinesSince(marker);
        CHECK(CountLinesContaining(lines, "ydotool backend unavailable (no ydotool on PATH") == 1);
        REQUIRE(notifier.WaitUntilIdleFor(3000));
        CHECK(recorder.calls().size() == 2);
        for (const Command& call : recorder.calls()) {
            const std::vector<std::string> args = call.args;
            CHECK(std::find(args.begin(), args.end(), "Press Ctrl+V to paste") != args.end());
        }
    }
    {
        // The binary is there, the daemon socket is not.
        ClipboardHarness clip;
        LinuxTextInjector injector;
        injector.SetRunner(clip.runner());
        WaylandSession session;
        FakePath path;
        path.Plant("wl-copy");
        path.Plant("wl-paste");
        path.Plant("ydotool");
        EnvUnset socket_env("YDOTOOL_SOCKET");
        EnvUnset runtime_dir("XDG_RUNTIME_DIR");
        injector.SetWaylandPasteBackend(Backend::Ydotool);
        lwf::Log::Info(marker);
        injector.InjectText("third");
        CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
        CHECK(clip.count_of(lwf::waylandpaste::kYdotoolBinary) == 0);
        const std::vector<std::string> lines = LinesSince(marker);
        CHECK(CountLinesContaining(lines, "ydotool backend unavailable (binary on PATH, "
                                         "no ydotoold socket") == 1);
    }
}

TEST_CASE("ydotool 0.1 on PATH refuses the chord with a warning instead of pressing wrong keys") {
    ClipboardHarness clip;
    // The 0.1.8 `key --help` names key sequences, not keycodes.
    clip.help_output = "Usage: key [--delay <ms>] <key sequence> ...";
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());
    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    injector.SetNotifier(&notifier);
    WaylandSession session;
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");
    path.Plant("ydotool");
    ScratchDir scratch("dialect");
    ScratchSocket socket(scratch.path("ydotoold.sock").string());
    EnvOverride socket_env("YDOTOOL_SOCKET", socket.path());
    injector.SetWaylandPasteBackend(Backend::Ydotool);

    injector.InjectText("dictated text");
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
    // Only the help probe ran: the chord itself was never sent.
    REQUIRE(clip.count_of(lwf::waylandpaste::kYdotoolBinary) == 1);
    CHECK(clip.calls().back().args == lwf::waylandpaste::YdotoolKeyHelpArgs());
    CHECK(clip.saw_copy_of("dictated text"));
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    REQUIRE(recorder.calls().size() == 1);
    const std::vector<std::string> args = recorder.calls()[0].args;
    CHECK(std::find(args.begin(), args.end(), "Press Ctrl+V to paste") != args.end());
}

TEST_CASE("ydotool 1.0 sends the chord, reports Delivered and posts no toast") {
    ClipboardHarness clip;
    clip.help_output = "Usage: key [OPTION]... [KEYCODES]...";
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());
    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    injector.SetNotifier(&notifier);
    WaylandSession session;
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");
    path.Plant("ydotool");
    ScratchDir scratch("v1");
    ScratchSocket socket(scratch.path("ydotoold.sock").string());
    EnvOverride socket_env("YDOTOOL_SOCKET", socket.path());
    injector.SetWaylandPasteBackend(Backend::Ydotool);
    DebugLogScope debug_log;
    const std::string marker = "wayland-paste-v1-marker-" + lwf_test::PidToken();
    lwf::Log::Info(marker);

    injector.InjectText("dictated text");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    // The copy came first, then the one-time dialect probe, then the chord
    // with the text nowhere in argv or stdin.
    const std::vector<Command> calls = clip.calls();
    REQUIRE(calls.size() == 4);
    CHECK(calls[0].executable == "wl-paste");
    CHECK(calls[1].executable == "wl-copy");
    CHECK(calls[2].executable == lwf::waylandpaste::kYdotoolBinary);
    CHECK(calls[2].args == lwf::waylandpaste::YdotoolKeyHelpArgs());
    CHECK(calls[3].executable == lwf::waylandpaste::kYdotoolBinary);
    CHECK(calls[3].args == lwf::waylandpaste::YdotoolKeyArgs());
    CHECK(clip.saw_copy_of("dictated text"));
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    CHECK(recorder.calls().empty());
    CHECK(CountLinesContaining(LinesSince(marker), "pasted via ydotool") == 1);

    // The probe is once per run: the next dictation goes straight to the chord.
    injector.InjectText("again");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    CHECK(clip.count_of(lwf::waylandpaste::kYdotoolBinary) == 3);
}

TEST_CASE("a ydotool chord that fails, times out or cannot launch is the manual outcome with a toast") {
    struct Case {
        const char* name;
        int exit_code;
        bool launched;
        bool timed_out;
        const char* log_text;
    };
    const Case cases[] = {
        {"exit", 2, true, false, "ydotool did not send the chord (exit 2)"},
        {"timeout", 0, true, true, "ydotool did not send the chord (timed out)"},
        {"nolaunch", 0, false, false, "ydotool did not send the chord (fork failed)"},
    };
    for (const Case& item : cases) {
        CAPTURE(item.name);
        ClipboardHarness clip;
        clip.help_output = "Usage: key [OPTION]... [KEYCODES]...";
        clip.chord_exit = item.exit_code;
        clip.chord_launched = item.launched;
        clip.chord_timed_out = item.timed_out;
        NotifierRecorder recorder;
        LinuxNotifier notifier(recorder.runner());
        LinuxTextInjector injector;
        injector.SetRunner(clip.runner());
        injector.SetNotifier(&notifier);
        WaylandSession session;
        FakePath path;
        path.Plant("wl-copy");
        path.Plant("wl-paste");
        path.Plant("notify-send");
        path.Plant("ydotool");
        ScratchDir scratch(std::string("fail-") + item.name);
        ScratchSocket socket(scratch.path("ydotoold.sock").string());
        EnvOverride socket_env("YDOTOOL_SOCKET", socket.path());
        injector.SetWaylandPasteBackend(Backend::Ydotool);
        const std::string marker =
            std::string("wayland-paste-fail-") + item.name + "-" + lwf_test::PidToken();
        lwf::Log::Info(marker);

        injector.InjectText("dictated text");
        CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
        CHECK(clip.saw_copy_of("dictated text"));  // the dictation stays on the clipboard
        CHECK(CountLinesContaining(LinesSince(marker), item.log_text) == 1);
        REQUIRE(notifier.WaitUntilIdleFor(3000));
        REQUIRE(recorder.calls().size() == 1);
        const std::vector<std::string> args = recorder.calls()[0].args;
        CHECK(std::find(args.begin(), args.end(), "Press Ctrl+V to paste") != args.end());
    }
}

TEST_CASE("the portal backend with no session bus is the manual outcome with a toast") {
    // No bus address and no runtime-dir socket: the wrapper's Connect()
    // fails, which the portal backend reports as a failed paste.
    ClipboardHarness clip;
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());
    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    injector.SetNotifier(&notifier);
    WaylandSession session;
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");
    EnvUnset bus("DBUS_SESSION_BUS_ADDRESS");
    EnvUnset runtime_dir("XDG_RUNTIME_DIR");
    injector.SetWaylandPasteBackend(Backend::Portal);

    injector.InjectText("dictated text");
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
    CHECK(clip.saw_copy_of("dictated text"));
    CHECK(clip.count_of(lwf::waylandpaste::kYdotoolBinary) == 0);
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    REQUIRE(recorder.calls().size() == 1);
    const std::vector<std::string> args = recorder.calls()[0].args;
    CHECK(std::find(args.begin(), args.end(), "Press Ctrl+V to paste") != args.end());
}

// ---- doctor ----------------------------------------------------------------

TEST_CASE("the wayland paste doctor row appears on Wayland only and reports the manual default") {
    lwf::cli::DoctorInputs in = WaylandDoctorInputs();
    const auto rows = lwf::cli::Diagnose(in);
    const lwf::cli::CheckResult* row = FindRow(rows, "wayland paste");
    REQUIRE(row != nullptr);
    CHECK(row->ok);
    CHECK_FALSE(row->required);
    CHECK_FALSE(row->informational);
    CHECK(row->detail == "manual (the dictation is copied; you press Ctrl+V)");
    CHECK(row->fix.empty());
    CHECK(lwf::cli::AllRequiredPass(rows));

    // X11 and headless never show the row.
    for (const lwf::linuxplatform::Session session : {lwf::linuxplatform::Session::X11,
                                                      lwf::linuxplatform::Session::Headless}) {
        in.session = session;
        CHECK(FindRow(lwf::cli::Diagnose(in), "wayland paste") == nullptr);
    }
}

TEST_CASE("the wayland paste doctor row reports whether the portal offers RemoteDesktop") {
    lwf::cli::DoctorInputs in = WaylandDoctorInputs();
    in.wayland_paste_backend = lwf::waylandpaste::kPortalValue;
    {
        in.portal_remote_desktop = true;
        const auto rows = lwf::cli::Diagnose(in);
        const lwf::cli::CheckResult* row = FindRow(rows, "wayland paste");
        REQUIRE(row != nullptr);
        CHECK(row->ok);
        CHECK(row->detail ==
              "portal (org.freedesktop.portal.RemoteDesktop is offered)");
        CHECK(row->fix.empty());
    }
    {
        in.portal_remote_desktop = false;
        const auto rows = lwf::cli::Diagnose(in);
        const lwf::cli::CheckResult* row = FindRow(rows, "wayland paste");
        REQUIRE(row != nullptr);
        CHECK_FALSE(row->ok);
        CHECK(row->detail ==
              "portal (org.freedesktop.portal.RemoteDesktop is not offered; pastes fall "
              "back to manual)");
        CHECK(row->fix == "install xdg-desktop-portal and xdg-desktop-portal-gnome, or set "
                          "wayland_paste_backend to manual");
        // Advisory: a configured backend that cannot work does not fail doctor.
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
}

TEST_CASE("the wayland paste doctor row reports the ydotool binary and the daemon socket") {
    lwf::cli::DoctorInputs in = WaylandDoctorInputs();
    in.wayland_paste_backend = lwf::waylandpaste::kYdotoolValue;
    {
        in.ydotool_binary_on_path = true;
        in.ydotool_socket_present = true;
        const auto rows = lwf::cli::Diagnose(in);
        const lwf::cli::CheckResult* row = FindRow(rows, "wayland paste");
        REQUIRE(row != nullptr);
        CHECK(row->ok);
        CHECK(row->detail == "ydotool (binary on PATH, daemon socket present)");
        CHECK(row->fix.empty());
    }
    {
        in.ydotool_binary_on_path = true;
        in.ydotool_socket_present = false;
        const auto rows = lwf::cli::Diagnose(in);
        const lwf::cli::CheckResult* row = FindRow(rows, "wayland paste");
        REQUIRE(row != nullptr);
        CHECK_FALSE(row->ok);
        CHECK(row->detail ==
              "ydotool (binary on PATH, no daemon socket (ydotoold listens at "
              "/run/ydotoold/socket or $XDG_RUNTIME_DIR/.ydotool_socket)); pastes fall back "
              "to manual");
        CHECK(row->fix == "install ydotool 1.0 or newer and start ydotoold, or set "
                          "wayland_paste_backend to manual");
    }
    {
        in.ydotool_binary_on_path = false;
        in.ydotool_socket_present = true;
        const auto rows = lwf::cli::Diagnose(in);
        const lwf::cli::CheckResult* row = FindRow(rows, "wayland paste");
        REQUIRE(row != nullptr);
        CHECK_FALSE(row->ok);
        CHECK(row->detail.find("ydotool (no binary on PATH, daemon socket present)") == 0);
    }
    {
        in.ydotool_binary_on_path = false;
        in.ydotool_socket_present = false;
        const auto rows = lwf::cli::Diagnose(in);
        const lwf::cli::CheckResult* row = FindRow(rows, "wayland paste");
        REQUIRE(row != nullptr);
        CHECK_FALSE(row->ok);
        CHECK(row->detail.find("ydotool (no binary on PATH, no daemon socket") == 0);
    }
}

TEST_CASE("the wayland paste doctor row names an unknown backend spelling") {
    lwf::cli::DoctorInputs in = WaylandDoctorInputs();
    in.wayland_paste_backend = "wtype";
    const auto rows = lwf::cli::Diagnose(in);
    const lwf::cli::CheckResult* row = FindRow(rows, "wayland paste");
    REQUIRE(row != nullptr);
    CHECK_FALSE(row->ok);
    CHECK(row->detail == "'wtype' is not a backend; pastes are manual (you press Ctrl+V)");
    CHECK(row->fix == "set wayland_paste_backend to manual, portal or ydotool");
}

TEST_CASE("probe ydotool reads the binary from PATH and the socket from the candidates") {
    FakePath path;
    path.Plant("ydotool");
    ScratchDir scratch("probe");
    ScratchSocket socket(scratch.path("ydotoold.sock").string());
    EnvOverride socket_env("YDOTOOL_SOCKET", socket.path());
    const lwf::waylandpaste::YdotoolAvailability both =
        lwf::waylandpaste::ProbeYdotool(socket.path(), "");
    CHECK(both.binary_on_path);
    CHECK(both.socket_present);
    const lwf::waylandpaste::YdotoolAvailability neither =
        lwf::waylandpaste::ProbeYdotool("/nonexistent.sock", "");
    CHECK(neither.binary_on_path);
    CHECK_FALSE(neither.socket_present);
}
