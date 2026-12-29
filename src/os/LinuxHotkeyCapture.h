#pragma once

// Portable press-to-capture and conflict-detection seam for Linux hotkeys
// (Issue #85: press-to-capture hotkey in setup and TUI).
//
// No X11 headers are exposed here: the chord state machine, formatting,
// validation and conflict checks compile and unit-test headless on any Linux
// build. Only CanCaptureChord() and CaptureNextChord() talk to the X server
// (when built with LWF_HAVE_X11); headless / Wayland-without-XWayland /
// non-X11 builds return CaptureStatus::Unavailable so callers fall back
// honestly to text entry.

#include "core/HotkeyBinding.h"
#include "core/SettingsStore.h"

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace lwf::linuxhotkey {

enum class CaptureStatus {
    Captured,     // a supported chord was captured
    Cancelled,    // user pressed Escape
    TimedOut,     // capture deadline expired before a chord completed
    Unavailable,  // no display backend / X11 not built / keyboard grab refused
    Error,        // captured key could not be mapped to a supported chord
};

struct CaptureResult {
    CaptureStatus status = CaptureStatus::Unavailable;
    std::string binding;  // canonical HotkeyBinding::Serialize form when Captured
    std::vector<std::uint32_t> keys;
    std::string message;
};

enum class ConflictKind {
    ExistingBinding,  // collides with another configured role
    AltGr,            // uses RightAlt / AltGr which can interfere with typing
    DesktopShortcut,  // commonly reserved by Linux desktop environments
};

struct ConflictWarning {
    ConflictKind kind = ConflictKind::ExistingBinding;
    std::string message;
};

// Default capture timeout matching LinuxHotkeyListener's learn-mode budget.
inline constexpr std::int64_t kCaptureTimeoutMs = 10'000;

// Pure state machine for turning a sequence of key press/release events into
// a captured chord. Supports:
//   - modifier(s) + non-modifier key (captured on the non-modifier press);
//   - standalone non-modifier key such as CapsLock or F9 (captured on press);
//   - modifier-only key or chord such as RightAlt or Ctrl+Win (captured when
//     the first held modifier is released without any non-modifier press);
//   - Escape always cancels immediately (even when held with modifiers);
//   - reaching deadline_ms cancels with TimedOut (wins over any key event).
class ChordCaptureState {
public:
    explicit ChordCaptureState(std::int64_t deadline_ms) : deadline_ms_(deadline_ms) {}

    // Feeds one key event. Returns a terminal CaptureResult when the capture
    // completes, cancels, times out, or fails; returns nullopt to keep waiting.
    std::optional<CaptureResult> OnKeyEvent(bool is_press,
                                            std::uint32_t vk,
                                            bool is_modifier,
                                            bool is_escape,
                                            const std::set<std::uint32_t>& state_modifiers,
                                            std::int64_t now_ms);

    // Checks the deadline between events so an idle session times out promptly.
    std::optional<CaptureResult> Tick(std::int64_t now_ms);

    // Currently held modifiers (for UI feedback while capturing).
    const std::set<std::uint32_t>& pending_modifiers() const { return pending_modifiers_; }

private:
    std::int64_t deadline_ms_ = 0;
    std::set<std::uint32_t> pending_modifiers_;
    std::set<std::uint32_t> peak_modifiers_;
};

// Formats a list of core VK codes into the canonical HotkeyBinding::Serialize
// string. Zero codes and duplicates are dropped. Pure.
std::string FormatCapturedChord(const std::vector<std::uint32_t>& keys);

// Validates that a chord string parses cleanly with HotkeyBinding::Parse and
// that every key in it maps to a Linux X11 keysym (so grabs can bind it).
// Returns {true, canonical_label} on success, or {false, reason} on failure.
std::pair<bool, std::string> TestChordSupport(const std::string& chord, BindingRole role);

// Detects conflicts between a candidate chord (for target_role) and:
//   - other configured bindings in settings (LoadBindingsLinux),
//   - AltGr / RightAlt layouts,
//   - common Linux desktop environment shortcuts.
// Pure.
std::vector<ConflictWarning> DetectConflicts(const std::string& chord,
                                             BindingRole target_role,
                                             const SettingsStore& settings);

// Maps a hotkey setting key name ("hotkey_ptt", "hotkey_handsfree",
// "hotkey_cancel", "hotkey_command", "hotkey_paste_last") to its BindingRole.
// Returns nullopt for any other setting key. Pure.
std::optional<BindingRole> BindingRoleForKey(const std::string& key);

// True when `key` is a chord-string hotkey setting eligible for press-to-capture.
bool IsCaptureHotkeyKey(const std::string& key);

// True when this build has X11 capture support and an X display is reachable.
bool CanCaptureChord();

// Grabs the keyboard on the current X display and captures the next chord,
// returning a CaptureResult. Always releases the keyboard grab before returning.
// Returns CaptureStatus::Unavailable when running headless or without X11.
CaptureResult CaptureNextChord(std::int64_t timeout_ms = kCaptureTimeoutMs);

}  // namespace lwf::linuxhotkey
