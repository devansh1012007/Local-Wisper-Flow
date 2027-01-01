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
#include "core/Onboarding.h"
#include "os/LinuxHotkeyCapture.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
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

// Issue #85: menu lines for setup step 2 (dictation key). Keeps options 1-3
// compatible with HotkeyKeysymFor/EffectiveHotkeyChoice, adds option 4 for
// press-to-capture (with honest headless fallback note when unavailable) and
// option 5 for typing a chord directly. Pure.
std::vector<std::string> HotkeyMenuLines(int current_keysym,
                                         const std::string& current_ptt,
                                         bool capture_available);

// Issue #85: validates a user-typed chord string for the given role and
// returns {true, canonical_chord} or {false, reason}. Pure.
std::pair<bool, std::string> ResolveTypedChord(const std::string& input, BindingRole role);

// Issue #85: renders the confirmation summary for a captured or typed chord,
// including validation status and any conflict warnings. Pure.
std::vector<std::string> FormatCaptureSummary(
    const std::string& chord,
    const std::vector<lwf::linuxhotkey::ConflictWarning>& warnings);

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

// Workstream A: optional Cloud STT provider step helpers. Pure.
std::vector<std::string> SttProviderMenuLines(const std::string& current_provider);
// Returns provider name ("local", "gnani", "elevenlabs", "muse"), "" to keep
// current/skip, or nullopt on invalid input.
std::optional<std::string> ParseSttProviderChoice(const std::string& answer,
                                                  const std::string& current_provider);
// Returns the contract host for a cloud provider (empty for local/unknown).
std::string CloudConsentHostFor(const std::string& provider);

// The interactive flow. Returns the process exit code.
int SetupMain();

}  // namespace lwf::cli::setup
