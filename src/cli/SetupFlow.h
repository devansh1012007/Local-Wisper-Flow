#pragma once

// `local-wisper-flow setup` (P2-1, FR-02): the guided first run - session
// check, hotkey choice, speech model download, microphone test, autostart.
// Every step is skippable (Enter keeps the current value, which makes a
// re-run resume instead of restart), every network action names the host and
// asks first (the model install shares the model command's consent gate),
// and the sizes shown come from models.json - never typed into code.
//
// The interactive loop lives in SetupMain(); the pure helpers (choice
// parsing, hotkey mapping, menu building) are unit-tested headless. EOF on
// stdin (closed pipe, non-interactive run) skips the current step instead
// of silently accepting its default - a skipped step stays skipped, never
// half-applied (R14-3/R14-7).

#include "cli/ModelCommand.h"
#include "cli/TriggerSocket.h"
#include "core/ConfigManager.h"
#include "core/Onboarding.h"
#include "os/LinuxHotkeyRules.h"
#include "os/LinuxLearnStatus.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace lwf::cli::setup {

// Parses "[1]"-style answers: empty -> default_choice; digits within
// [1, max] -> the number; anything else -> nullopt. Pure.
std::optional<int> ParseChoice(const std::string& answer, int default_choice, int max);

// The keysym for a hotkey menu option (1 = Right Alt, 2 = Caps Lock).
// X11 keysym values, matching src/os/LinuxKeysym.cpp tables. Pure.
std::uint32_t HotkeyKeysymFor(int option);

// The effective hotkey option for a chosen answer: "keep the current key"
// (3) without a current key (<= 0) is the default option (1) - the menu only
// offers 3 when a key exists, and a stale "3" answer must never write
// keysym 0 (R14-6). Pure.
int EffectiveHotkeyChoice(int choice, int current_keysym);

// The menu body for the model step (index -> "1) ggml-base.en.bin (141 MiB)").
// Sizes come from the catalog only. Pure.
std::vector<std::string> ModelMenu(const std::vector<model::Row>& rows);

// The model index chosen from an answer (0-based index into rows; -1 = skip
// step). Pure.
int ModelChoiceIndex(const std::string& answer, const std::vector<model::Row>& rows);

// The note printed for the microphone test step in builds without capture
// support (light builds): the canonical E-01 catalog one-liner, so the
// setup flow shows the same text as doctor/report/notifier (spec 3.4).
// Pure.
std::string MicTestUnavailableNote();

// #30: the FAIL lines for setup step 4 when the configured mic_device
// matches none of the enumerated capture devices. The step refuses to test
// the session default in that case - a green test on a different device is
// exactly the false OK the issue describes. Pure.
std::vector<std::string> MicDeviceMissingLines(const std::string& mic_device,
                                               const std::vector<std::string>& devices);


// --- Issue #85: setup step 2's press-to-capture -------------------------------
//
// The daemon captures the chord (only it owns the X11 keyboard grab); setup
// asks it over the trigger socket, polls learn.status like the TUI does,
// shows the chord, warns when it shadows another binding (keep or cancel - a
// kept chord is saved through the normal config path and reloaded into the
// daemon), then runs the one-shot chord test. The pure parts are below; the
// flow that talks to the daemon is RunDictationKeyCapture behind CaptureSeams
// (Mains.cpp wires the real socket, status file, stdin/stdout and reload).

// The user-facing name of the chord push-to-talk is bound to RIGHT NOW: the
// explicit hotkey_ptt chord when set, else the legacy single key
// (hotkey_keysym), else "" (nothing to name). The menu's "current:" line and
// "keeping the current key (...)" show this - a capture writes hotkey_ptt and
// leaves hotkey_keysym untouched, so reading the keysym alone showed the old
// key after a capture (review round 1, minor). Pure.
std::string CurrentDictationKeyName(const SettingsStore& store);

// "  captured: <chord> (saved as <key>)" - the chord by its key names
// (hotkey::DisplayChord); the store keeps the stored text. Pure.
std::string CapturedChordLine(const std::string& stored_label, const std::string& key);

// The shadowing warning for a captured chord that is NOT saved: one line per
// conflict naming the other binding, then the question. Pure.
std::vector<std::string> CaptureConflictLines(
    const std::string& stored_label, const std::vector<lwf::linuxplatform::hotkey::ChordConflict>& conflicts);

// True when the user's answer to "keep it anyway? [y/N]" keeps the chord:
// "y" or "yes" in any case, surrounding whitespace tolerated; anything else,
// including a closed stdin (nullopt), cancels. Pure.
bool AnswerKeepsChord(const std::optional<std::string>& answer);

// The "  test: ..." line for the daemon's first test-hotkey reply (the grab
// state) and for its result. Pure.
std::string ChordTestGrabLine(const lwf::linuxplatform::hotkey::TestReply& reply);
std::string ChordTestResultLine(lwf::linuxplatform::hotkey::TestReplyKind kind);

// Everything RunDictationKeyCapture does outside pure computation, so the
// flow runs headless against a real trigger::Server in the tests.
struct CaptureSeams {
    // trigger::Send(command, argument, timeout_ms).
    std::function<lwf::cli::trigger::ClientResult(lwf::cli::trigger::Command, const std::string&, int)>
        send;
    // CLOCK_MONOTONIC milliseconds (LinuxLearnStatus's SteadyNowMs).
    std::function<std::int64_t()> now;
    // The daemon's learn.status line, or nullopt when there is none.
    std::function<std::optional<lwf::linuxplatform::LearnStatus>()> read_status;
    // The user's answer on stdin (nullopt = closed).
    std::function<std::optional<std::string>()> read_line;
    // One line of output (without the newline).
    std::function<void(const std::string&)> print;
    // The poll pause (100 ms in setup; tests shorten it).
    std::function<void()> wait;
    // Saves the kept chord (`stored_label`, the stored text) under `key` into
    // config.json and reloads the daemon; true when it was saved, false when
    // the save failed (the chord was not changed).
    std::function<bool(ConfigManager&, const std::string& key, const std::string& stored_label)>
        save_and_reload;
};

// Runs the capture for the push-to-talk chord (hotkey_ptt): asks the daemon,
// waits for the outcome, shows the chord, handles a conflict (keep / cancel),
// then runs the chord test and prints its result. Returns 1 when a kept chord
// could not be saved (setup must fail: R14-5), 0 otherwise. The seams carry
// all I/O; the decision logic is pure and tested through them.
int RunDictationKeyCapture(const CaptureSeams& seams, ConfigManager& config);


// Issue #85: setup step 2's press-to-capture option - asks the daemon to
// capture the next chord (trigger socket, learn-hotkey), shows it, warns
// when it shadows another binding (keep or cancel) and runs the chord test.
// App glue (it wires the real socket, status file, stdin/stdout and daemon
// reload into RunDictationKeyCapture), so it lives in Mains.cpp. Returns 1
// when a kept chord could not be saved (setup must fail), 0 otherwise.
int CaptureDictationKey(ConfigManager& config);

// The interactive flow. Returns the process exit code.
int SetupMain();

}  // namespace lwf::cli::setup
