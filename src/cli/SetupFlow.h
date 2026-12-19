#pragma once

// `local-wisper-flow setup` (P2-1, FR-02): the guided first run - session
// check, hotkey choice, speech model download, microphone test, autostart.
// Every step is skippable (Enter keeps the current value, which makes a
// re-run resume instead of restart), every network action names the host and
// asks first (the model install shares the model command's consent gate),
// and the sizes shown come from models.json - never typed into code.
//
// The interactive loop lives in SetupMain(); the pure helpers (choice
// parsing, hotkey mapping, menu building) are unit-tested headless.

#include "cli/ModelCommand.h"
#include "core/Onboarding.h"

#include <cstdint>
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

// The menu body for the model step (index -> "1) ggml-base.en.bin (141 MiB)").
// Sizes come from the catalog only. Pure.
std::vector<std::string> ModelMenu(const std::vector<model::Row>& rows);

// The model index chosen from an answer (0-based index into rows; -1 = skip
// step). Pure.
int ModelChoiceIndex(const std::string& answer, const std::vector<model::Row>& rows);

// The interactive flow. Returns the process exit code.
int SetupMain();

}  // namespace lwf::cli::setup
