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

#include <cstdint>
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
// The pause row's label: the state its tick shows, so the row reads the same
// way whether the tick is set or not (clicking it toggles the state).
constexpr const char* kPauseItemLabel = "Paused";

struct TrayView {
    // StatusNotifierItem Status property: "Passive" (Idle), "Active"
    // (Listening, Transcribing, Paused) or "NeedsAttention" (Error).
    std::string status;
    std::string icon_name;
    std::string title;
    // Always "<title> - <state word>"; never variable input.
    std::string tooltip;
    // The state word alone ("idle", ...), for surfaces that show the title
    // and the state as two fields (the StatusNotifierItem ToolTip).
    std::string state_word;
    // INVARIANT: checked == !dictation_enabled and the label names the state
    // the tick shows (kPauseItemLabel), both independent of `state` - an
    // error latched while dictation is paused still shows a ticked "Paused"
    // row. A ticked row reading "Resume dictation" (an action label with a
    // state tick) read as the opposite of the truth.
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
constexpr int kMenuIdTogglePause = 2;  // the "Paused" check row: a click toggles it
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

// The action a DBusMenu Event stands for: only the "clicked" event on an
// action row is an activation. The other event ids the DBusMenu specification
// defines ("hover", "opened", "closed") and every event on a non-action row
// are NoOp.
TrayAction ActionForMenuEvent(int id, const std::string& event_id);

// ---- StatusNotifierItem property values (pure data) ----------------------
// The strings the org.kde.StatusNotifierItem interface exposes for one view
// (https://www.freedesktop.org/wiki/Specifications/StatusNotifierItem/).
// Icon pixmaps are left empty: a themed icon name is all the project has.
struct SniProperties {
    std::string category = "ApplicationStatus";
    std::string id = "local-wisper-flow";
    std::string title;
    std::string status;                 // Passive | Active | NeedsAttention
    std::int32_t window_id = 0;         // int32: the item belongs to no window
    std::string icon_name;
    std::string attention_icon_name;    // same themed icon: no variant exists
    std::string overlay_icon_name;      // ""
    std::string attention_movie_name;   // "": there is no animated icon
    std::string tooltip_icon_name;      // ToolTip field 1
    std::string tooltip_title;          // ToolTip field 3
    std::string tooltip_description;    // ToolTip field 4
    bool item_is_menu = false;
    std::string menu = "/MenuBar";
};

SniProperties MakeSniProperties(const TrayView& view);

// What changed between two views - the PropertiesChanged payload is the
// changed properties only, and the DBusMenu update is sent only when a menu
// row changed.
struct TrayViewDiff {
    bool status_changed = false;
    bool tooltip_changed = false;
    bool menu_changed = false;  // the status row or the pause row reads differently
};

TrayViewDiff DiffTrayViews(const TrayView& before, const TrayView& after);

// ---- DBusMenu layout (pure data) ------------------------------------------
// One node of the com.canonical.dbusmenu layout tree: an id, its properties
// and its children. The root is id 0 with children-display "menu".
struct MenuValue {
    enum class Kind { Bool, Int32, String };
    static MenuValue AsBool(bool value);
    static MenuValue AsInt32(std::int32_t value);
    static MenuValue AsString(std::string value);

    Kind kind = Kind::String;
    bool boolean = false;
    std::int32_t integer = 0;
    std::string text;

    bool operator==(const MenuValue& other) const;
    bool operator!=(const MenuValue& other) const { return !(*this == other); }
};

struct MenuNode {
    int id = 0;
    std::vector<std::pair<std::string, MenuValue>> properties;
    std::vector<MenuNode> children;

    const MenuValue* Find(const std::string& name) const;
    bool operator==(const MenuNode& other) const;
    bool operator!=(const MenuNode& other) const { return !(*this == other); }
};

// The DBusMenu "type" property of every node this builder makes. The
// specification defines two types, "standard" (an item that can be clicked
// to trigger an action or show another menu) and "separator"; this menu has
// no separator row, so every node, the root included, is a standard item.
constexpr const char* kMenuNodeTypeStandard = "standard";

// The whole menu for `view`: root 0 -> [status row, pause row, Settings row].
MenuNode BuildMenuLayout(const TrayView& view);

// The node with `id` (the root for 0), or nullptr when no row has that id.
const MenuNode* FindMenuNode(const MenuNode& root, int id);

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
