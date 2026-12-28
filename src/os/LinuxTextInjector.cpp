#include "os/LinuxTextInjector.h"

#include "core/InjectionException.h"
#include "core/Log.h"
#include "os/LinuxNotifier.h"

#include <cstdlib>
#include <memory>
#include <thread>
#include <unistd.h>

#ifdef LWF_HAVE_XTST
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XKB.h>  // XkbUseCoreKbd (W04-2)
#include <X11/extensions/XTest.h>
#endif

#include <cctype>
#include <chrono>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

constexpr int kToolTimeoutMs = 2000;

// [[maybe_unused]]: only called from the LWF_HAVE_XTST injection path - the
// non-XTST build would otherwise flag it unused (analyzer sweep 2026-12-20).
[[maybe_unused]] std::uint32_t DecodeUtf8(const std::string& text, std::size_t& index) {
    const unsigned char first = static_cast<unsigned char>(text[index]);
    std::size_t length = 1;
    if ((first & 0x80u) == 0x00u) {
        length = 1;
    } else if ((first & 0xE0u) == 0xC0u) {
        length = 2;
    } else if ((first & 0xF0u) == 0xE0u) {
        length = 3;
    } else if ((first & 0xF8u) == 0xF0u) {
        length = 4;
    }
    if (index + length > text.size()) {
        ++index;
        return 0xFFFFFFFFu;  // malformed tail: untypable, forces fallback
    }
    std::uint32_t codepoint = first & (length == 1 ? 0x7Fu : (0xFFu >> (length + 1)));
    for (std::size_t offset = 1; offset < length; ++offset) {
        const unsigned char next = static_cast<unsigned char>(text[index + offset]);
        if ((next & 0xC0u) != 0x80u) {
            index += length;
            return 0xFFFFFFFFu;
        }
        codepoint = (codepoint << 6) | (next & 0x3Fu);
    }
    index += length;
    return codepoint;
}

// Readback command for the clipboard tool: wl-copy pairs with wl-paste on
// Wayland (xclip otherwise), xclip/xsel read back themselves.
lwf::process::Command ClipboardReadbackCommand(const std::string& tool,
                                               LinuxTextInjector::Session session) {
    lwf::process::Command command;
    if (tool == "wl-copy") {
        command.executable = session == LinuxTextInjector::Session::Wayland ? "wl-paste" : "xclip";
    } else {
        command.executable = tool;
    }
    if (command.executable == "wl-paste") {
        command.args = {"--no-newline"};
    } else if (command.executable == "xclip") {
        command.args = {"-selection", "clipboard", "-o"};
    } else if (command.executable == "xsel") {
        command.args = {"--clipboard", "--output"};
    }
    return command;
}

// Copy command that places <text> on the clipboard through stdin.
lwf::process::Command ClipboardCopyCommand(const std::string& tool) {
    lwf::process::Command command;
    command.executable = tool;
    if (tool == "wl-copy") {
        command.args = {"--type", "text/plain;charset=utf-8"};
    } else if (tool == "xclip") {
        command.args = {"-selection", "clipboard"};
    } else if (tool == "xsel") {
        command.args = {"--clipboard", "--input"};
    }
    return command;
}

// W04-2 (post-fix review): with CapsLock locked, the server delivers a
// plain letter as its uppercase and a Shift+letter as its lowercase
// (XKB's ALPHABETIC interpretation on stock layouts - verified against a
// live X server: state 0x0002/0x0003 on the h key yield H/h). The typed
// path therefore plans the case-INVERTED letter: planning 'H' taps
// Shift+h, which the locked CapsLock renders as 'h' in the target app.
// ASCII and Latin-1 case pairs only; everything else has no case to
// invert and passes through untouched (x D7/xF7 are signs, xDF has no
// uppercase in Latin-1, xFF pairs outside it).
// [[maybe_unused]]: only called from the LWF_HAVE_XTST injection path.
[[maybe_unused]] std::uint32_t InvertCaseForCapsLock(std::uint32_t codepoint) {
    if (codepoint >= 'A' && codepoint <= 'Z') {
        return codepoint + 0x20;
    }
    if (codepoint >= 'a' && codepoint <= 'z') {
        return codepoint - 0x20;
    }
    if ((codepoint >= 0xC0 && codepoint <= 0xD6) || (codepoint >= 0xD8 && codepoint <= 0xDE)) {
        return codepoint + 0x20;
    }
    if ((codepoint >= 0xE0 && codepoint <= 0xF6) || (codepoint >= 0xF8 && codepoint <= 0xFE)) {
        return codepoint - 0x20;
    }
    return codepoint;
}

std::string ToLowerAscii(const std::string& input) {
    std::string out = input;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

// SECURITY: D-Bus object paths returned from external tool output must stay
// strictly within the RemoteDesktop portal session namespace and contain only
// valid object-path characters before being passed back into gdbus argv.
bool IsSafePortalSessionPath(const std::string& path) {
    constexpr const char* kPrefix = "/org/freedesktop/portal/desktop/session/";
    const std::size_t prefix_len = std::char_traits<char>::length(kPrefix);
    if (path.size() <= prefix_len || path.compare(0, prefix_len, kPrefix) != 0) {
        return false;
    }
    if (path.back() == '/') {
        return false;
    }
    for (std::size_t i = prefix_len; i < path.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(path[i]);
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '/';
        if (!ok) {
            return false;
        }
        if (c == '/' && path[i - 1] == '/') {
            return false;
        }
    }
    return true;
}

lwf::process::Command PortalCallBase(const std::string& method) {
    lwf::process::Command cmd;
    cmd.executable = "gdbus";
    cmd.args = {"call", "--session",
                "--dest", "org.freedesktop.portal.Desktop",
                "--object-path", "/org/freedesktop/portal/desktop",
                "--method", "org.freedesktop.portal.RemoteDesktop." + method};
    return cmd;
}

}  // namespace

struct LinuxTextInjector::Impl {
#ifdef LWF_HAVE_XTST
    Display* display = nullptr;

    ~Impl() {
        if (display != nullptr) {
            XCloseDisplay(display);
            display = nullptr;
        }
    }

    Display* Open() {
        if (display == nullptr) {
            display = XOpenDisplay(nullptr);
        }
        return display;
    }

    void TapKey(KeyCode keycode) {
        XTestFakeKeyEvent(display, keycode, True, CurrentTime);
        XTestFakeKeyEvent(display, keycode, False, CurrentTime);
    }

    void TapChord(KeyCode keycode, unsigned int mods) {
        const KeyCode shift = XKeysymToKeycode(display, XK_Shift_L);
        if ((mods & ShiftMask) != 0 && shift != 0) {
            XTestFakeKeyEvent(display, shift, True, CurrentTime);
        }
        TapKey(keycode);
        if ((mods & ShiftMask) != 0 && shift != 0) {
            XTestFakeKeyEvent(display, shift, False, CurrentTime);
        }
    }
#endif
};

LinuxTextInjector::LinuxTextInjector()
    : impl_(new Impl), runner_(lwf::process::RealRunner()),
      focus_probe_(ResolveFocusedWindowOwner) {}

LinuxTextInjector::~LinuxTextInjector() {
    // A pending restore may still be in its settling delay; join it so the
    // thread never touches a destroyed injector (or its runner/notifier).
    if (restore_thread_.joinable()) {
        restore_thread_.join();
    }
    delete impl_;
}

void LinuxTextInjector::SetRunner(lwf::process::Runner runner) {
    runner_ = std::move(runner);
}

void LinuxTextInjector::SetFocusedWindowProbe(std::function<FocusedWindowOwner()> probe) {
    focus_probe_ = std::move(probe);
}

LinuxTextInjector::Session LinuxTextInjector::DetectSession() {
    const char* forced = std::getenv("LWF_INJECT_MODE");
    if (forced != nullptr) {
        const std::string mode(forced);
        if (mode == "x11") {
            return Session::X11;
        }
        if (mode == "wayland" || mode == "clipboard") {
            return Session::Wayland;
        }
    }
    if (std::getenv("WAYLAND_DISPLAY") != nullptr) {
        return Session::Wayland;
    }
    if (std::getenv("DISPLAY") != nullptr) {
        return Session::X11;
    }
    return Session::Headless;
}

std::uint32_t LinuxTextInjector::CharToKeysym(std::uint32_t codepoint) {
    switch (codepoint) {
        case U'\n':
        case U'\r':
            return 0xff0d;  // XK_Return
        case U'\t':
            return 0xff09;  // XK_Tab
        default:
            break;
    }
    if (codepoint < 0x20u || codepoint == 0x7Fu) {
        return 0;  // other control characters: not typable
    }
    if (codepoint <= 0xFFu) {
        return codepoint;  // Latin-1 keysyms are the codepoints themselves
    }
    return 0x01000000u | codepoint;  // Unicode keysym range
}

std::string LinuxTextInjector::ChooseClipboardTool(Session session) {
    const char* wayland_tools[] = {"wl-copy", "xclip", "xsel"};
    const char* x11_tools[] = {"xclip", "xsel", "wl-copy"};
    const char* const* tools = session == Session::Wayland ? wayland_tools : x11_tools;
    const int count = session == Session::Wayland
                          ? static_cast<int>(sizeof(wayland_tools) / sizeof(wayland_tools[0]))
                          : static_cast<int>(sizeof(x11_tools) / sizeof(x11_tools[0]));
    for (int index = 0; index < count; ++index) {
        if (lwf::process::Exists(tools[index])) {
            return tools[index];
        }
    }
    return std::string();
}

bool LinuxTextInjector::ParseWaylandAutoPasteEnv(const char* value) {
    if (value == nullptr || value[0] == '\0') {
        return false;
    }
    const std::string lower = ToLowerAscii(value);
    return lower == "1" || lower == "true" || lower == "yes" || lower == "on";
}

bool LinuxTextInjector::WaylandAutoPasteEnabled() const {
    const int override_value = wayland_auto_paste_.load();
    if (override_value >= 0) {
        return override_value == 1;
    }
    return ParseWaylandAutoPasteEnv(std::getenv("LWF_WAYLAND_AUTO_PASTE"));
}

LinuxTextInjector::WaylandPasteBackend LinuxTextInjector::ChooseWaylandPasteBackend(
    bool gdbus_available, bool ydotool_available) {
    if (gdbus_available) {
        return WaylandPasteBackend::RemoteDesktopPortal;
    }
    if (ydotool_available) {
        return WaylandPasteBackend::Ydotool;
    }
    return WaylandPasteBackend::ClipboardOnly;
}

std::string LinuxTextInjector::ParsePortalSessionHandle(const std::string& gdbus_output) {
    constexpr const char* kPrefix = "/org/freedesktop/portal/desktop/session/";
    const std::size_t start = gdbus_output.find(kPrefix);
    if (start == std::string::npos) {
        return std::string();
    }
    std::size_t end = start;
    while (end < gdbus_output.size()) {
        const unsigned char c = static_cast<unsigned char>(gdbus_output[end]);
        const bool is_delimiter = c == '\'' || c == '"' || c == ')' || c == ',' ||
                                  c == '}' || c == '>' || std::isspace(c) != 0;
        if (is_delimiter) {
            break;
        }
        ++end;
    }
    const std::string candidate = gdbus_output.substr(start, end - start);
    return IsSafePortalSessionPath(candidate) ? candidate : std::string();
}

lwf::process::Command LinuxTextInjector::BuildPortalCreateSessionCommand(
    const std::string& handle_token, const std::string& session_token) {
    lwf::process::Command cmd = PortalCallBase("CreateSession");
    cmd.args.push_back("{'handle_token': <'" + handle_token + "'>, "
                       "'session_handle_token': <'" + session_token + "'>}");
    return cmd;
}

lwf::process::Command LinuxTextInjector::BuildPortalSelectDevicesCommand(
    const std::string& session_handle, const std::string& handle_token) {
    lwf::process::Command cmd = PortalCallBase("SelectDevices");
    cmd.args.push_back(session_handle);
    // types: <uint32 1> requests keyboard input only (no pointer/touchscreen).
    cmd.args.push_back("{'handle_token': <'" + handle_token + "'>, 'types': <uint32 1>}");
    return cmd;
}

lwf::process::Command LinuxTextInjector::BuildPortalStartCommand(
    const std::string& session_handle, const std::string& handle_token) {
    lwf::process::Command cmd = PortalCallBase("Start");
    cmd.args.push_back(session_handle);
    cmd.args.push_back("");  // parent_window: daemon has no top-level window
    cmd.args.push_back("{'handle_token': <'" + handle_token + "'>}");
    return cmd;
}

lwf::process::Command LinuxTextInjector::BuildPortalKeyCommand(
    const std::string& session_handle, int keycode, bool pressed) {
    lwf::process::Command cmd = PortalCallBase("NotifyKeyboardKeycode");
    cmd.args.push_back(session_handle);
    cmd.args.push_back("{}");
    cmd.args.push_back(std::to_string(keycode));
    cmd.args.push_back(pressed ? "1" : "0");
    return cmd;
}

lwf::process::Command LinuxTextInjector::BuildYdotoolPasteCommand() {
    lwf::process::Command cmd;
    cmd.executable = "ydotool";
    cmd.args = {"key",
                std::to_string(kEvdevLeftCtrl) + ":1",
                std::to_string(kEvdevKeyV) + ":1",
                std::to_string(kEvdevKeyV) + ":0",
                std::to_string(kEvdevLeftCtrl) + ":0"};
    return cmd;
}

bool LinuxTextInjector::IsPortalPermissionDenied(const lwf::process::RunResult& result) {
    if (result.launched && result.exit_code == 0) {
        return false;
    }
    const std::string combined = ToLowerAscii(result.output + "\n" + result.error);
    return combined.find("accessdenied") != std::string::npos ||
           combined.find("notallowed") != std::string::npos ||
           combined.find("permission denied") != std::string::npos ||
           combined.find("permissiondenied") != std::string::npos ||
           combined.find("cancelled") != std::string::npos ||
           combined.find("canceled") != std::string::npos;
}

bool LinuxTextInjector::HasUnsafeModifiersDown(std::uint32_t depressed_mods) {
    return (depressed_mods & kTypingUnsafeModifierMask) != 0;
}

bool LinuxTextInjector::InjectViaTyping(const std::string& text) {
#ifdef LWF_HAVE_XTST
    Display* display = impl_->Open();
    if (display == nullptr) {
        return false;
    }

    // W04-2 (post-fix review): the typed path is only safe when the server
    // delivers the plan's keycodes the way the plan was built. The plan
    // below resolves each keysym against GROUP 0 levels
    // (XkbKeycodeToKeysym(display, keycode, 0, ...)), but the server
    // translates synthetic keycodes with the CURRENTLY LOCKED group and
    // the focused app translates them the same way: with a second layout
    // group active (e.g. Russian), every Latin keysym still resolves
    // (XKeysymToKeycode searches the flattened core map over ALL groups),
    // the group-0 verification still passes - and the app receives the
    // group-1 glyph. Silent garbage. Read the live XKB state once per
    // injection (one round trip; the state is server-global, so this
    // display sees what any other client locked):
    //   - group != 0: the typed plan cannot be trusted; fall back to the
    //     clipboard path, which pastes the exact text (layout-independent);
    //   - CapsLock locked (LockMask): every Shift+letter step comes out
    //     case-inverted, so cased letters are inverted before planning.
    // The fast typed path stays for the common case: group 0, no CapsLock
    // (or CapsLock compensated by InvertCaseForCapsLock).
    XkbStateRec xkb_state{};
    if (XkbGetState(display, XkbUseCoreKbd, &xkb_state) != Success) {
        // Without a reliable modifier snapshot, direct typing or a synthetic
        // paste chord could become a shortcut. Refuse instead of guessing.
        throw InjectionException(
            ErrorCode::InjectFailed,
            "cannot verify keyboard modifiers; release held keys and try again");
    }

    // The PTT chord may release its first key before the remaining modifiers.
    // Do not inject into that window: Ctrl/Alt/Super can turn every character
    // into a shortcut and Shift can silently change the text. Poll the live
    // XKB depressed-modifier state for a bounded interval, then fail closed.
    const auto modifier_deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(kModifierReleaseTimeoutMs);
    while (HasUnsafeModifiersDown(xkb_state.base_mods)) {
        if (std::chrono::steady_clock::now() >= modifier_deadline) {
            throw InjectionException(
                ErrorCode::InjectFailed,
                "a modifier key is still held; release Shift, Ctrl, Alt or Super and retry");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (XkbGetState(display, XkbUseCoreKbd, &xkb_state) != Success) {
            throw InjectionException(
                ErrorCode::InjectFailed,
                "keyboard modifier state became unavailable; release held keys and retry");
        }
    }

    if (xkb_state.group != 0) {
        lwf::Log::Info("active keyboard group is not the base group; using the "
                      "clipboard path so the injected text is layout-independent");
        return false;
    }
    const bool caps_lock = (xkb_state.locked_mods & LockMask) != 0;

    std::vector<std::pair<KeyCode, unsigned int>> plan;
    std::size_t index = 0;
    while (index < text.size()) {
        std::uint32_t codepoint = DecodeUtf8(text, index);
        if (caps_lock) {
            codepoint = InvertCaseForCapsLock(codepoint);
        }
        const std::uint32_t keysym = CharToKeysym(codepoint);
        if (keysym == 0) {
            return false;  // control characters: fall back to clipboard
        }
        // Classic keysym -> (keycode, shift) resolution: the keycode via
        // XKeysymToKeycode, then compare the key's level-0/level-1 keysyms
        // to decide whether Shift is required. Anything reachable only
        // through AltGr or dead levels falls back to the clipboard path.
        const KeyCode keycode = XKeysymToKeycode(display, keysym);
        if (keycode == 0) {
            return false;  // not on this keyboard layout
        }
        unsigned int mods = 0;
        const KeySym level0 = XkbKeycodeToKeysym(display, keycode, 0, 0);
        const KeySym level1 = XkbKeycodeToKeysym(display, keycode, 0, 1);
        if (level0 != keysym) {
            if (level1 == keysym) {
                mods |= ShiftMask;
            } else {
                return false;  // AltGr/dead-level only: too layout-fragile
            }
        }
        plan.emplace_back(keycode, mods);
    }

    unsigned int sync_counter = 0;
    for (const auto& step : plan) {
        impl_->TapChord(step.first, step.second);
        if (++sync_counter % 16 == 0) {
            XSync(display, False);
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    }
    XSync(display, False);
    return true;
#else
    (void)text;
    return false;  // built without XTest: clipboard path only
#endif
}

void LinuxTextInjector::InjectViaClipboard(const std::string& text) {
    const Session session = DetectSession();
    const std::string tool = ChooseClipboardTool(session);
    if (tool.empty()) {
        throw InjectionException(
            ErrorCode::InjectFailed,
            "no clipboard helper found (install wl-clipboard or xclip)");
    }

    const lwf::process::Command readback = ClipboardReadbackCommand(tool, session);
    std::string previous;
    bool had_previous = false;
    if (!readback.executable.empty() && lwf::process::Exists(readback.executable)) {
        const lwf::process::RunResult saved = runner_(readback, "", kToolTimeoutMs);
        if (saved.launched && saved.exit_code == 0) {
            previous = saved.output;
            had_previous = true;
        }
    }

    const lwf::process::Command copy = ClipboardCopyCommand(tool);
    const lwf::process::RunResult copied = runner_(copy, text, kToolTimeoutMs);
    if (!copied.launched || copied.exit_code != 0) {
        throw InjectionException(ErrorCode::ClipboardBusy,
                                 "clipboard copy failed: " +
                                     (copied.error.empty()
                                          ? ("exit " + std::to_string(copied.exit_code))
                                          : copied.error));
    }

    if (inject_delay_ms_ > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(inject_delay_ms_));
    }

#ifdef LWF_HAVE_XTST
    if (session == Session::X11 && PasteViaXTest()) {
        last_outcome_.store(InjectionOutcome::Delivered);
        if (had_previous) {
            RestoreClipboardLater(previous, text);
        }
        return;
    }
#else
    (void)0;
#endif
    if (session == Session::Wayland && WaylandAutoPasteEnabled()) {
        const WaylandPasteResult paste = PasteOnWayland();
        if (paste.pasted) {
            lwf::Log::Info("wayland auto-paste: " + paste.detail);
            last_outcome_.store(InjectionOutcome::Delivered);
            return;
        }
        if (!paste.detail.empty()) {
            lwf::Log::Warning("wayland auto-paste unavailable: " + paste.detail);
        }
        last_outcome_.store(InjectionOutcome::ClipboardOnly);
        if (notifier_ != nullptr) {
            notifier_->Notify("Dictation ready",
                              "Press Ctrl+V to paste (auto-paste unavailable)", 5000);
        }
        if (had_previous) {
            RestoreClipboardLater(previous, text);
        }
        return;
    }

    // Wayland (opted out) or X11 without a usable XTest chord: the user still
    // needs to paste manually; this is not a delivered dictation.
    last_outcome_.store(InjectionOutcome::ClipboardOnly);
    if (notifier_ != nullptr) {
        notifier_->Notify("Dictation ready", "Press Ctrl+V to paste", 5000);
    }
    if (had_previous) {
        RestoreClipboardLater(previous, text);
    }
}

LinuxTextInjector::WaylandPasteResult LinuxTextInjector::PasteViaRemoteDesktopPortal() {
    WaylandPasteResult result;
    static std::atomic<std::uint64_t> counter{0};
    const std::string seq = std::to_string(++counter);
    const std::string create_token = "lwf_create_" + seq;
    const std::string session_token = "lwf_session_" + seq;

    const lwf::process::RunResult created =
        runner_(BuildPortalCreateSessionCommand(create_token, session_token), "", kToolTimeoutMs);
    if (!created.launched || created.exit_code != 0) {
        result.portal_denied = IsPortalPermissionDenied(created);
        result.detail = result.portal_denied
                            ? "XDG RemoteDesktop portal denied CreateSession"
                            : "XDG RemoteDesktop portal CreateSession failed";
        return result;
    }

    const std::string session_handle = ParsePortalSessionHandle(created.output);
    if (session_handle.empty()) {
        result.detail = "XDG RemoteDesktop portal did not return a valid session handle";
        return result;
    }

    const lwf::process::RunResult selected = runner_(
        BuildPortalSelectDevicesCommand(session_handle, "lwf_select_" + seq), "", kToolTimeoutMs);
    if (!selected.launched || selected.exit_code != 0) {
        result.portal_denied = IsPortalPermissionDenied(selected);
        result.detail = result.portal_denied
                            ? "XDG RemoteDesktop portal denied keyboard access in SelectDevices"
                            : "XDG RemoteDesktop portal SelectDevices failed";
        return result;
    }

    const lwf::process::RunResult started = runner_(
        BuildPortalStartCommand(session_handle, "lwf_start_" + seq), "", kToolTimeoutMs);
    if (!started.launched || started.exit_code != 0) {
        result.portal_denied = IsPortalPermissionDenied(started);
        result.detail = result.portal_denied
                            ? "XDG RemoteDesktop portal session was denied or cancelled"
                            : "XDG RemoteDesktop portal Start failed";
        return result;
    }

    // Send Ctrl+V via evdev keycodes. Track pressed state so a mid-chord
    // failure always attempts best-effort releases (never leave Ctrl stuck).
    const lwf::process::RunResult ctrl_down =
        runner_(BuildPortalKeyCommand(session_handle, kEvdevLeftCtrl, true), "", kToolTimeoutMs);
    if (!ctrl_down.launched || ctrl_down.exit_code != 0) {
        result.portal_denied = IsPortalPermissionDenied(ctrl_down);
        result.detail = "XDG RemoteDesktop portal rejected Ctrl key-down";
        return result;
    }

    const lwf::process::RunResult v_down =
        runner_(BuildPortalKeyCommand(session_handle, kEvdevKeyV, true), "", kToolTimeoutMs);
    if (!v_down.launched || v_down.exit_code != 0) {
        result.portal_denied = IsPortalPermissionDenied(v_down);
        (void)runner_(BuildPortalKeyCommand(session_handle, kEvdevLeftCtrl, false), "",
                      kToolTimeoutMs);
        result.detail = "XDG RemoteDesktop portal rejected V key-down";
        return result;
    }

    const lwf::process::RunResult v_up =
        runner_(BuildPortalKeyCommand(session_handle, kEvdevKeyV, false), "", kToolTimeoutMs);
    const lwf::process::RunResult ctrl_up =
        runner_(BuildPortalKeyCommand(session_handle, kEvdevLeftCtrl, false), "", kToolTimeoutMs);
    if (!v_up.launched || v_up.exit_code != 0 || !ctrl_up.launched || ctrl_up.exit_code != 0) {
        result.detail = "XDG RemoteDesktop portal failed while releasing Ctrl+V";
        return result;
    }

    result.pasted = true;
    result.backend = WaylandPasteBackend::RemoteDesktopPortal;
    result.detail = "pasted via XDG RemoteDesktop portal";
    return result;
}

LinuxTextInjector::WaylandPasteResult LinuxTextInjector::PasteViaYdotool() {
    WaylandPasteResult result;
    const lwf::process::RunResult run = runner_(BuildYdotoolPasteCommand(), "", kToolTimeoutMs);
    if (!run.launched || run.exit_code != 0) {
        result.detail = run.error.empty()
                            ? ("ydotool failed (exit " + std::to_string(run.exit_code) +
                               "; ensure ydotoold is running and /dev/uinput is accessible)")
                            : ("ydotool failed: " + run.error);
        return result;
    }
    result.pasted = true;
    result.backend = WaylandPasteBackend::Ydotool;
    result.detail = "pasted via ydotool fallback";
    return result;
}

LinuxTextInjector::WaylandPasteResult LinuxTextInjector::PasteOnWayland() {
    const bool has_gdbus = lwf::process::Exists("gdbus");
    const bool has_ydotool = lwf::process::Exists("ydotool");
    const WaylandPasteBackend primary = ChooseWaylandPasteBackend(has_gdbus, has_ydotool);
    if (primary == WaylandPasteBackend::ClipboardOnly) {
        return WaylandPasteResult{
            false, WaylandPasteBackend::ClipboardOnly, false,
            "neither gdbus (XDG RemoteDesktop portal) nor ydotool is available on PATH; "
            "install libglib2.0-bin or ydotool, or press Ctrl+V manually"};
    }

    bool portal_denied = false;
    std::string portal_error;
    if (has_gdbus) {
        const WaylandPasteResult portal = PasteViaRemoteDesktopPortal();
        if (portal.pasted) {
            return portal;
        }
        portal_denied = portal.portal_denied;
        portal_error = portal.detail;
    }

    if (has_ydotool) {
        WaylandPasteResult ydotool = PasteViaYdotool();
        ydotool.portal_denied = portal_denied;
        if (ydotool.pasted) {
            return ydotool;
        }
        std::string combined = portal_error.empty() ? ydotool.detail
                                                    : (portal_error + "; " + ydotool.detail);
        return WaylandPasteResult{false, WaylandPasteBackend::ClipboardOnly, portal_denied, combined};
    }

    return WaylandPasteResult{
        false, WaylandPasteBackend::ClipboardOnly, portal_denied,
        portal_error + " (install ydotool as a fallback or press Ctrl+V manually)"};
}

bool LinuxTextInjector::PasteViaXTest() {
#ifdef LWF_HAVE_XTST
    Display* display = impl_->Open();
    if (display == nullptr) {
        return false;
    }
    const KeyCode control = XKeysymToKeycode(display, XK_Control_L);
    const KeyCode v = XKeysymToKeycode(display, XK_v);
    if (control == 0 || v == 0) {
        return false;
    }
    XTestFakeKeyEvent(display, control, True, CurrentTime);
    impl_->TapKey(v);
    XTestFakeKeyEvent(display, control, False, CurrentTime);
    XSync(display, False);
    return true;
#else
    return false;
#endif
}

void LinuxTextInjector::RestoreClipboardLater(const std::string& saved,
                                               const std::string& injected) {
    // Best-effort mirror of the Windows restore: give the target app a beat
    // to consume the paste, then put the previous content back - but only
    // after re-reading the clipboard and confirming it still holds our text
    // (FR-11, P1-6/audit H10). The thread is joinable (joined by the
    // destructor and before a new restore is scheduled) so it can safely use
    // the injector's members and never outlives the injector.
    if (restore_thread_.joinable()) {
        // A pending restore from an earlier dictation finishes first; it
        // re-reads the clipboard, sees the newer injection is not its own
        // text, and stands down without clobbering anything.
        restore_thread_.join();
    }
    if (!restore_async_) {
        // Test seam: run the restore decision inline so it is deterministic.
        // The 150ms settling delay exists only for the real async path.
        RestoreClipboardIfOurs(saved, injected);
        return;
    }
    restore_thread_ = std::thread([this, saved, injected]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        RestoreClipboardIfOurs(saved, injected);
    });
}

bool LinuxTextInjector::RestoreClipboardIfOurs(const std::string& saved,
                                                 const std::string& injected) {
    const Session session = DetectSession();
    if (session == Session::Wayland) {
        // FR-11 on Wayland: the paste happens whenever the user presses
        // Ctrl+V after the toast; there is no observable "paste settled"
        // moment, so a timed restore would race the user's paste and make it
        // read the OLD clipboard. Chosen behavior (recorded in the P1-6
        // PROGRESS row): skip the restore, keep the dictation on the
        // clipboard, and tell the user the previous clipboard was left in
        // place.
        lwf::Log::Info(
            "wayland session: previous clipboard left in place (no restore)");
        if (notifier_ != nullptr) {
            notifier_->Notify("Dictation", "Previous clipboard left in place", 5000);
        }
        return false;
    }

    const std::string tool = ChooseClipboardTool(session);
    if (tool.empty()) {
        lwf::Log::Info("no clipboard helper; cannot restore the previous clipboard");
        return false;
    }
    const lwf::process::Command readback = ClipboardReadbackCommand(tool, session);
    if (readback.executable.empty() || !lwf::process::Exists(readback.executable)) {
        lwf::Log::Info("clipboard readback unavailable; cannot verify, restore skipped");
        return false;
    }
    const lwf::process::RunResult current = runner_(readback, "", kToolTimeoutMs);
    if (!current.launched || current.exit_code != 0) {
        lwf::Log::Info("clipboard readback failed; cannot verify, restore skipped");
        return false;
    }
    if (current.output != injected) {
        // FR-11: the clipboard no longer holds our text - the user copied
        // something else, and their copy wins over our restore.
        lwf::Log::Info("clipboard changed since injection; keeping the user's copy");
        if (notifier_ != nullptr) {
            notifier_->Notify("Dictation", "Clipboard changed; your copy was kept", 5000);
        }
        return false;
    }
    const lwf::process::Command copy = ClipboardCopyCommand(tool);
    const lwf::process::RunResult restored = runner_(copy, saved, kToolTimeoutMs);
    if (!restored.launched || restored.exit_code != 0) {
        lwf::Log::Info("clipboard restore copy failed");
        return false;
    }
    return true;
}

void LinuxTextInjector::InjectText(const std::string& text) {
    if (text.empty()) {
        last_outcome_.store(InjectionOutcome::Delivered);
        return;
    }
    last_outcome_.store(InjectionOutcome::Delivered);
    // FR-09 focus guard (P1-3, audit H5): refuse before any typing or
    // clipboard write when the focused X11 window belongs to a different
    // uid (for example, a root-owned editor or administrator application).
    // This checks the window owner's uid only; it does NOT detect a sudo
    // password prompt running inside a terminal owned by the current user.
    // Ownership is best effort: if it cannot be determined (headless, no
    // X11, native Wayland window, missing _NET_WM_PID), proceed and log once.
    if (focus_probe_) {
        const FocusedWindowOwner owner = focus_probe_();
        if (owner == FocusedWindowOwner::OtherUser) {
            lwf::Log::Warning(
                "focused window is owned by another uid; refusing to inject");
            throw InjectionException(
                ErrorCode::InjectBlockedElevated,
                "focused window belongs to another user; refusing to inject. "
                "This guard cannot detect password prompts inside same-user terminals.");
        }
        if (owner == FocusedWindowOwner::Unknown && !focus_unknown_logged_) {
            focus_unknown_logged_ = true;
            lwf::Log::Info("focused-window owner unknown (headless/Wayland); "
                           "injection proceeds best-effort (FR-09)");
        }
    }

    const Session session = DetectSession();
    if (session == Session::Headless) {
        throw InjectionException(ErrorCode::InjectFailed,
                                 "no display server; cannot place text in an app");
    }

#ifdef LWF_HAVE_XTST
    if (session == Session::X11 && InjectViaTyping(text)) {
        last_outcome_.store(InjectionOutcome::Delivered);
        return;
    }
    lwf::Log::Debug(session == Session::X11
                        ? "direct typing unavailable; using clipboard path"
                        : "wayland session; using clipboard path");
#else
    lwf::Log::Debug("built without XTest; using clipboard path");
#endif
    InjectViaClipboard(text);
}
