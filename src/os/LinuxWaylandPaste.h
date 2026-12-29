#pragma once

// Issue #82: automatic paste on Wayland. Ubuntu 24.04's default GNOME
// session is Wayland, where no API lets an unfocused app inject text, so
// every dictation used to end on the clipboard with a "press Ctrl+V" toast.
// The additive config key `wayland_paste_backend` selects how the daemon
// delivers the paste chord once the text is on the clipboard:
//
//   manual  (default) - nothing is sent; the toast asks the user to paste.
//                       Exactly the behaviour before this issue.
//   portal  - the Ctrl+V chord is emulated through the XDG Desktop Portal
//             RemoteDesktop API on the session bus (src/os/LinuxPortalPaste,
//             built only with libdbus-1). The user approves a portal dialog
//             once; the started session is reused for later dictations.
//   ydotool - `ydotool key 29:1 47:1 47:0 29:0` through the shell-free
//             subprocess runner (needs ydotool 1.0 or newer and its daemon).
//
// Every failure of an automatic backend falls back to the manual outcome:
// the dictation stays on the clipboard and the toast names the keystroke.
//
// This header is the Xlib-free and D-Bus-free half: the key's vocabulary,
// the chord as both backends spell it, the ydotool command line and socket
// lookup, and the doctor's availability inputs. The D-Bus half lives in
// LinuxPortalPaste.h (LWF_HAVE_DBUS only).

#include <cstdint>
#include <string>
#include <vector>

namespace lwf::waylandpaste {

// The config key and its three spellings (the values users write).
constexpr char kConfigKey[] = "wayland_paste_backend";
constexpr char kManualValue[] = "manual";
constexpr char kPortalValue[] = "portal";
constexpr char kYdotoolValue[] = "ydotool";

enum class Backend { Manual, Portal, Ydotool };

// What ParseBackend made of a configured value. Pure.
struct ParsedBackend {
    Backend backend = Backend::Manual;
    // False when the value was not one of the three spellings: the backend
    // is then Manual and the daemon warns once per value, so a typo never
    // silently disables an automatic backend the user believes is on.
    bool known = true;
};

// "" is Manual and known (the schema default is written as "manual", and an
// older config.json that predates the key reads as the default).
ParsedBackend ParseBackend(const std::string& value);

// The config spelling of a backend ("manual", "portal", "ydotool").
const char* ToString(Backend backend);

// ---- The paste chord ------------------------------------------------------
// X keysyms as keysymdef.h defines them (XK_Control_L, XK_v): what the
// portal's NotifyKeyboardKeysym takes.
constexpr std::int32_t kKeysymControlLeft = 0xffe3;
constexpr std::int32_t kKeysymV = 0x0076;
// Pressed / released states of NotifyKeyboardKeysym (org.freedesktop.portal.
// RemoteDesktop XML: "0: Released, 1: Pressed").
constexpr std::uint32_t kKeyReleased = 0;
constexpr std::uint32_t kKeyPressed = 1;

// One key event of the chord.
struct ChordKey {
    std::int32_t keysym;
    std::uint32_t state;
};

// Ctrl down, V down, V up, Ctrl up - the order both backends send.
const std::vector<ChordKey>& PasteChord();

// ---- ydotool --------------------------------------------------------------
// The ydotool 1.0 command line: `key` takes "<keycode>:<pressed>" pairs
// with the kernel's evdev keycodes (the project README and
// Client/tool_key.c; the codes are KEY_LEFTCTRL and KEY_V in
// linux/input-event-codes.h). ydotool 0.1 - the version Ubuntu 24.04's
// `apt install ydotool` gives - parses `key` arguments as key NAMES
// (ctrl+v), so the same argv would press the wrong keys there. The
// ydotool 1.0 `key --help` text names the syntax ("[KEYCODES]..."), which
// is what the dialect probe below looks for.
constexpr char kYdotoolBinary[] = "ydotool";
// What `ydotool key --help` prints in 1.0 (Client/tool_key.c show_help).
constexpr char kYdotoolKeycodeSyntaxMarker[] = "[KEYCODES]";
// Bounded wait for one ydotool run (its default 12 ms key delay times four
// keys, plus the daemon socket round trips).
constexpr int kYdotoolTimeoutMs = 2000;

// argv for the chord, without argv[0]: {"key", "29:1", "47:1", "47:0", "29:0"}.
std::vector<std::string> YdotoolKeyArgs();
// The argv that makes ydotool print its `key` usage without emitting a key.
std::vector<std::string> YdotoolKeyHelpArgs();
// True when the help output is the 1.0 keycode syntax. Pure.
bool HelpNamesKeycodeSyntax(const std::string& help_output);

// Where ydotoold listens, in the order ydotool 1.0 itself looks
// (Client/ydotool.c): $YDOTOOL_SOCKET when set, else
// $XDG_RUNTIME_DIR/.ydotool_socket, else /tmp/.ydotool_socket. The
// system-service path /run/ydotoold/socket is probed as well. Pure: the
// caller passes the two environment values ("" = unset).
std::vector<std::string> YdotoolSocketCandidates(const std::string& socket_env,
                                                 const std::string& runtime_dir);
// First candidate that is a socket, or "".
std::string FindYdotoolSocket(const std::string& socket_env, const std::string& runtime_dir);

// What the doctor row and the paste path need to know about ydotool.
struct YdotoolAvailability {
    bool binary_on_path = false;
    bool socket_present = false;
};
// Probes PATH for the binary and the socket candidates. Pure in effect:
// two file-system reads, no subprocess.
YdotoolAvailability ProbeYdotool(const std::string& socket_env, const std::string& runtime_dir);

}  // namespace lwf::waylandpaste
