#pragma once

// Tray indicator model for the Linux daemon (issue #84) - the PURE part.
//
// Everything here is data: no Xlib, no D-Bus, no subprocess. The daemon
// reduces what it already observes to one TrayState (LinuxTrayStateSource.h),
// maps that to the StatusNotifierItem strings a shell renders (TrayView) and
// to the menu rows the DBusMenu side exposes. The D-Bus connection wrapper is
// a separate component that only consumes this model, so every decision about
// what the tray shows is unit-testable without a session bus.
//
// Privacy: a rendered field is built from fixed strings only. Engine error
// text is accepted by MakeTrayView and deliberately never rendered - details
// can carry filesystem paths (the model path), and a tooltip is a hover
// surface - so the Error view stays the fixed word "error". Transcripts never
// reach this header at all.

#include <string>
#include <vector>

namespace lwf::tray {

enum class TrayState { Idle, Listening, Transcribing, Paused, Error };

// The state word the view renders ("idle", "listening", ...).
const char* ToString(TrayState state);

// The themed icon every state uses: the one the project already names in its
// notify-send calls (src/os/LinuxNotifier.cpp, kIconName). The repo knows no
// muted or busy variant, so no state invents one; the Status property, the
// tooltip and the menu carry the state instead.
constexpr const char* kIconName = "audio-input-microphone";
constexpr const char* kTitle = "Local WisperFlow";

struct TrayView {
    // StatusNotifierItem Status property: "Passive" (Idle), "Active"
    // (Listening, Transcribing, Paused) or "NeedsAttention" (Error).
    std::string status;
    std::string icon_name;
    std::string title;
    // Always "<title> - <state word>"; never variable input.
    std::string tooltip;
    // INVARIANT: checked == !dictation_enabled and the label names the action
    // a click performs, both independent of `state` - an error latched while
    // dictation is paused still offers "Resume dictation", checked.
    bool pause_item_checked = false;
    std::string pause_item_label;
    // The disabled first menu row: "Status: <state word>".
    std::string status_item_label;
};

// `error_text` is ignored on purpose (see the privacy note above); it is a
// parameter so callers can hand it over and the no-leak rule is pinned by
// test rather than by convention at every call site.
TrayView MakeTrayView(TrayState state, bool dictation_enabled,
                      const std::string& error_text = std::string());

enum class TrayAction { TogglePause, OpenSettings, NoOp };

// Stable DBusMenu item ids. Shells address menu items by id, so these are
// never renumbered; a new row gets the next free id.
constexpr int kMenuIdStatus = 1;       // disabled status row
constexpr int kMenuIdTogglePause = 2;  // Pause dictation / Resume dictation
constexpr int kMenuIdSettings = 3;     // opens the settings TUI

struct TrayMenuItem {
    int id = 0;
    std::string label;
    bool enabled = true;
    bool checkable = false;
    bool checked = false;
};

std::vector<TrayMenuItem> MakeMenu(const TrayView& view);

// The action a menu activation stands for; anything that is not an action row
// (the status row, separators, unknown ids) is NoOp.
TrayAction ActionForMenuId(int id);

// Best-effort argv that opens the settings TUI (`app`, by default the
// installed binary name) in a new terminal, or an empty vector when no way is
// known (the caller shows a notice). Resolution: `xdg-terminal-exec <app>`
// when that tool is on PATH, else `$TERMINAL -e <app>` when $TERMINAL names a
// single executable that can be found. $TERMINAL values that look like a
// command line (whitespace or shell syntax) are refused rather than parsed:
// the result is always an argv vector for the shell-free runner, never a
// shell string.
std::vector<std::string> SettingsCommand(const std::string& app = "local-wisper-flow");

}  // namespace lwf::tray
