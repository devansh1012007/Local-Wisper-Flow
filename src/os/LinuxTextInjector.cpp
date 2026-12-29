#include "os/LinuxTextInjector.h"

#include "core/InjectionException.h"
#include "core/Log.h"
#include "os/LinuxNotifier.h"
#include "os/X11SelectionPolicy.h"

#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <memory>
#include <thread>
#include <sstream>
#include <unistd.h>

#ifdef LWF_HAVE_X11
#include "os/X11SelectionOwner.h"
#endif

// Issue #82: the portal backend exists only in builds with libdbus-1; the
// config value then degrades to the manual paste with one warning.
#ifdef LWF_HAVE_DBUS
#include "os/LinuxPortalPaste.h"
#endif

#ifdef LWF_HAVE_XTST
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <X11/extensions/XKB.h>  // XkbUseCoreKbd (W04-2)
#include <X11/extensions/XTest.h>
#endif

#include <chrono>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

constexpr int kToolTimeoutMs = 2000;

#ifdef LWF_HAVE_XTST
bool FocusedWindowIsTerminal(Display* display) {
    Window focused = None;
    int revert_to = 0;
    if (XGetInputFocus(display, &focused, &revert_to) == 0 ||
        focused == None || focused == PointerRoot) {
        return false;
    }
    const Window root = DefaultRootWindow(display);
    for (int depth = 0; depth < 12 && focused != None && focused != root; ++depth) {
        XClassHint hint{};
        if (XGetClassHint(display, focused, &hint)) {
            std::string names;
            if (hint.res_name != nullptr) {
                names += hint.res_name;
            }
            if (hint.res_class != nullptr) {
                if (!names.empty()) names += " ";
                names += hint.res_class;
            }
            if (hint.res_name != nullptr) XFree(hint.res_name);
            if (hint.res_class != nullptr) XFree(hint.res_class);
            if (LinuxTextInjector::IsTerminalWindowClass(names)) {
                return true;
            }
        }

        Window query_root = None;
        Window parent = None;
        Window* children = nullptr;
        unsigned int child_count = 0;
        if (!XQueryTree(display, focused, &query_root, &parent, &children, &child_count)) {
            if (children != nullptr) XFree(children);
            break;
        }
        if (children != nullptr) XFree(children);
        if (parent == None || parent == focused || parent == root) {
            break;
        }
        focused = parent;
    }
    return false;
}
#endif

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
lwf::process::Command ClipboardReadbackCommand(const std::string& tool) {
    lwf::process::Command command;
    if (tool == "wl-copy") {
        // wl-copy and wl-paste are a pair regardless of the detected desktop
        // session (wl-copy may be the last-resort tool on X11 too).
        command.executable = "wl-paste";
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

// Enumerate offered data formats BEFORE replacing a clipboard. xsel cannot
// reliably expose TARGETS, so the injector refuses that path rather than risk
// overwriting an image, file list or rich-text payload.
lwf::process::Command ClipboardTargetsCommand(const std::string& tool) {
    lwf::process::Command command;
    if (tool == "wl-copy") {
        command.executable = "wl-paste";
        command.args = {"--list-types"};
    } else if (tool == "xclip") {
        command.executable = "xclip";
        command.args = {"-selection", "clipboard", "-o", "-t", "TARGETS"};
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

// Issue #63: how often the paste-observed restore polls the owner.
// DECISION: polling, not an event hand-off from the owner. Measured
// (2026-12-28, through the RestoreClock seam): a paste costs 30 wakeups
// (the restore fires at kMinElapsedBeforePasteRestoreMs), a dictation
// nobody pastes 150 at the default delay and 1000 at the 10 s maximum,
// each 9-16 us of thread CPU - the sleep itself; the poll's reads cost
// 0.04 us - so 0.3-0.5 ms of CPU per paste. A condition-variable hand-off
// would save that for a blocking wait on the LinuxSelectionOwner seam and
// a signal path from the owner's event thread, and would move the restore
// at most one poll interval earlier.
constexpr int kRestorePollMs = 10;
// Bound (in kRestorePollMs steps) on the wait for the SelectionClear that
// announces the restore copy's xclip has taken the selection over, so the
// clipboard is not left unowned between the in-process owner and xclip.
constexpr int kTakeoverWaitMs = 500;

// The production owner exists only in builds with X11; an empty factory
// (no X11, and lwf_tests) keeps the xclip path unchanged.
LinuxTextInjector::SelectionOwnerFactory DefaultSelectionOwnerFactory() {
#ifdef LWF_HAVE_X11
    return [] { return std::make_shared<X11SelectionOwner>(); };
#else
    return nullptr;
#endif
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

#ifdef LWF_HAVE_DBUS
    // Issue #82: created on first use on the engine thread, which is also
    // the thread every paste runs on (PortalPaste's contract); the
    // destructor closes the portal connection.
    std::unique_ptr<lwf::waylandpaste::PortalPaste> portal;
#endif
};

LinuxTextInjector::LinuxTextInjector()
    : impl_(new Impl), runner_(lwf::process::RealRunner()),
      focus_probe_(ResolveFocusedWindowOwner),
      selection_owner_factory_(DefaultSelectionOwnerFactory()) {}

LinuxTextInjector::~LinuxTextInjector() {
    // A pending restore may still be waiting for the paste or the delay;
    // join it so the thread never touches a destroyed injector (or its
    // runner/notifier) and so the in-process owner it may hold is released
    // only after the thread is gone.
    if (restore_thread_.joinable()) {
        restore_thread_.join();
    }
    delete impl_;
}

void LinuxTextInjector::SetRunner(lwf::process::Runner runner) {
    runner_ = std::move(runner);
}

void LinuxTextInjector::SetSelectionOwnerFactory(SelectionOwnerFactory factory) {
    selection_owner_factory_ = std::move(factory);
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

bool LinuxTextInjector::HasNonTextClipboardTargets(const std::string& targets) {
    std::istringstream lines(targets);
    std::string target;
    while (std::getline(lines, target)) {
        const auto first = target.find_first_not_of(" \t\r");
        if (first == std::string::npos) {
            continue;
        }
        target = target.substr(first);
        const auto last = target.find_last_not_of(" \t\r");
        target.resize(last + 1);
        std::transform(target.begin(), target.end(), target.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        // X11 protocol bookkeeping targets are not user payloads.
        if (target == "targets" || target == "timestamp" || target == "multiple" ||
            target == "save_targets" || target == "atom" || target == "integer") {
            continue;
        }
        if (target == "utf8_string" || target == "string" || target == "text" ||
            target == "compound_text" || target.rfind("text/plain", 0) == 0) {
            continue;
        }
        // Includes image/*, text/html, text/uri-list (copied files/URLs),
        // application/* and vendor-specific clipboard formats.
        return true;
    }
    return false;
}

bool LinuxTextInjector::HasPlainTextClipboardTarget(const std::string& targets) {
    std::istringstream lines(targets);
    std::string target;
    while (std::getline(lines, target)) {
        const auto first = target.find_first_not_of(" \t\r");
        if (first == std::string::npos) {
            continue;
        }
        target = target.substr(first);
        const auto last = target.find_last_not_of(" \t\r");
        target.resize(last + 1);
        std::transform(target.begin(), target.end(), target.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (target == "utf8_string" || target == "string" || target == "text" ||
            target == "compound_text" || target.rfind("text/plain", 0) == 0) {
            return true;
        }
    }
    return false;
}

bool LinuxTextInjector::RequiresClipboardPaste(const std::string& text) {
    return text.find_first_of("\r\n") != std::string::npos;
}

bool LinuxTextInjector::IsTerminalWindowClass(const std::string& window_class) {
    std::string lowered = window_class;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static const char* const terminal_classes[] = {
        // "org.gnome.terminal" is the dotted WM_CLASS instance GNOME
        // Terminal reports on X11 (res_name "gnome-terminal-server",
        // res_class "Gnome-terminal") - the hyphenated entry alone never
        // matched it, so the multiline-paste fallback never engaged there.
        "xterm", "urxvt", "rxvt", "gnome-terminal", "org.gnome.terminal",
        "konsole", "xfce4-terminal", "tilix", "terminator", "alacritty",
        "kitty", "wezterm", "foot", "sakura", "mate-terminal",
        "deepin-terminal", "qterminal", "lxterminal", "st-256color", "stterm"
    };
    for (const char* name : terminal_classes) {
        if (lowered.find(name) != std::string::npos) {
            return true;
        }
    }
    return false;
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

    // A literal newline must be inserted as document text, not as a Return
    // key event (which can submit chat messages or execute terminal lines).
    // DECISION: evaluated after the modifier guard so the synthetic paste
    // chord the clipboard path sends (Ctrl+V / Ctrl+Shift+V) is never
    // synthesized while a modifier is held or the XKB state is untrusted
    // (#60) - the same ordering as the group/untypable fallbacks below.
    if (RequiresClipboardPaste(text)) {
        return false;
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
    last_paste_target_terminal_ = false;
    const std::string tool = ChooseClipboardTool(session);
    if (tool.empty()) {
        throw InjectionException(
            ErrorCode::InjectFailed,
            "no clipboard helper found (install wl-clipboard or xclip)");
    }

    const lwf::process::Command targets_command = ClipboardTargetsCommand(tool);
    if (targets_command.executable.empty() ||
        !lwf::process::Exists(targets_command.executable)) {
        throw InjectionException(
            ErrorCode::ClipboardBusy,
            "cannot inspect clipboard formats safely (install xclip or wl-clipboard); "
            "refusing to overwrite existing clipboard contents");
    }
    const lwf::process::RunResult targets =
        runner_(targets_command, "", kToolTimeoutMs);
    if (!targets.launched) {
        throw InjectionException(
            ErrorCode::ClipboardBusy,
            "could not launch clipboard format inspection; refusing to overwrite clipboard");
    }
    // wl-paste reports an empty Wayland clipboard as exit 1 with one of these
    // explicit diagnostics. Treat only those known-empty results as an empty
    // target list; every other non-zero exit is an inspection failure.
    std::string target_diagnostic = targets.output;
    std::transform(target_diagnostic.begin(), target_diagnostic.end(),
                   target_diagnostic.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    const bool empty_wayland_clipboard =
        tool == "wl-copy" && targets.exit_code == 1 &&
        (target_diagnostic.find("no selection") != std::string::npos ||
         target_diagnostic.find("nothing is copied") != std::string::npos);
    const bool empty_x11_clipboard =
        tool == "xclip" && targets.exit_code == 1 &&
        (target_diagnostic.find("target targets not available") != std::string::npos ||
         target_diagnostic.find("no owner for the clipboard selection") !=
             std::string::npos);
    if (targets.exit_code != 0 &&
        !empty_wayland_clipboard && !empty_x11_clipboard) {
        throw InjectionException(
            ErrorCode::ClipboardBusy,
            "could not inspect existing clipboard formats; refusing to overwrite clipboard");
    }
    const std::string available_targets =
        (empty_wayland_clipboard || empty_x11_clipboard) ? std::string() : targets.output;
    if (HasNonTextClipboardTargets(available_targets)) {
        throw InjectionException(
            ErrorCode::ClipboardBusy,
            "clipboard contains non-plain-text data (for example an image or copied file); "
            "clear it before dictating so its contents are preserved");
    }

    const bool has_previous_text = HasPlainTextClipboardTarget(available_targets);
    const lwf::process::Command readback = ClipboardReadbackCommand(tool);
    std::string previous;
    bool had_previous = false;
    if (has_previous_text) {
        if (readback.executable.empty() || !lwf::process::Exists(readback.executable)) {
            throw InjectionException(
                ErrorCode::ClipboardBusy,
                "cannot preserve the current text clipboard; refusing to replace it");
        }
        const lwf::process::RunResult saved = runner_(readback, "", kToolTimeoutMs);
        if (!saved.launched || saved.exit_code != 0) {
            throw InjectionException(
                ErrorCode::ClipboardBusy,
                "could not save the current text clipboard; refusing to replace it");
        }
        previous = saved.output;
        had_previous = true;
    }

    // Issue #63: on X11 the dictation is placed by owning the CLIPBOARD
    // selection in-process, which makes the paste observable and lets the
    // restore follow the application's request instead of a timer. xclip is
    // the X11 clipboard tool here; with another tool, without a factory
    // (no X11 build) or when the selection cannot be owned, the copy below
    // runs unchanged and the restore stays the timed one.
    //
    // INVARIANT: a restore thread left over from an earlier dictation is
    // finished before the selection is owned again - its restore copy must
    // not interleave with the new ownership - and at most one owner is
    // alive at a time (the X error trap has one layer per owner).
    std::shared_ptr<LinuxSelectionOwner> owner;
    if (session == Session::X11 && tool == "xclip" && selection_owner_factory_) {
        JoinPendingRestore();
        clipboard_owner_.reset();
        std::shared_ptr<LinuxSelectionOwner> candidate = selection_owner_factory_();
        if (candidate != nullptr) {
            bool owned = false;
            try {
                owned = candidate->Own(text);
            } catch (const std::exception& error) {
                // Starting the owner's event thread can fail under thread
                // exhaustion; that is the same degradation as a refused
                // ownership.
                lwf::Log::Warning(std::string("x11 clipboard owner could not start (") +
                                  error.what() + "); using xclip");
            }
            if (owned) {
                owner = std::move(candidate);
            } else {
                // Not adopted: whatever the candidate took hold of is
                // released here, whether or not anything else shares it.
                candidate->Release();
            }
        }
        clipboard_owner_ = owner;
    }
    if (owner == nullptr) {
        const lwf::process::Command copy = ClipboardCopyCommand(tool);
        const lwf::process::RunResult copied = runner_(copy, text, kToolTimeoutMs);
        if (!copied.launched || copied.exit_code != 0) {
            throw InjectionException(ErrorCode::ClipboardBusy,
                                     "clipboard copy failed: " +
                                         (copied.error.empty()
                                              ? ("exit " + std::to_string(copied.exit_code))
                                              : copied.error));
        }
    }

    if (inject_delay_ms_ > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(inject_delay_ms_));
    }

#ifdef LWF_HAVE_XTST
    if (session == Session::X11 && PasteViaXTest()) {
        last_outcome_.store(InjectionOutcome::Delivered);
        if (had_previous) {
            ScheduleRestore(owner, previous, text);
        }
        return;
    }
#else
    (void)0;
#endif
    // Issue #82: on Wayland an opt-in backend sends the paste chord itself
    // once the text is on the clipboard. The restore policy is unchanged
    // (Wayland keeps the dictation on the clipboard and says so), so only
    // the outcome and the toast differ. Any failure lands in the manual
    // outcome below, the dictation still on the clipboard.
    const lwf::waylandpaste::Backend backend = wayland_backend_.load();
    if (session == Session::Wayland && backend != lwf::waylandpaste::Backend::Manual) {
        const bool pasted = backend == lwf::waylandpaste::Backend::Portal
                                ? PasteViaPortal()
                                : PasteViaYdotool();
        if (pasted) {
            last_outcome_.store(InjectionOutcome::Delivered);
            if (had_previous) {
                ScheduleRestore(owner, previous, text);
            }
            return;
        }
    }
    // Wayland (or X11 without a usable XTest chord): the user still
    // needs to paste manually; this is not a delivered dictation.
    last_outcome_.store(InjectionOutcome::ClipboardOnly);
    if (notifier_ != nullptr) {
        notifier_->Notify("Dictation ready",
                          last_paste_target_terminal_ ? "Press Ctrl+Shift+V to paste"
                                                      : "Press Ctrl+V to paste",
                          5000);
    }
    if (had_previous) {
        ScheduleRestore(owner, previous, text);
    }
}

bool LinuxTextInjector::PasteViaPortal() {
#ifdef LWF_HAVE_DBUS
    if (impl_->portal == nullptr) {
        impl_->portal = std::make_unique<lwf::waylandpaste::PortalPaste>(
            lwf::waylandpaste::MakeSessionBusTransport());
    }
    if (impl_->portal->PasteChord()) {
        return true;
    }
    lwf::Log::Warning(std::string("wayland paste: portal backend did not paste (") +
                      lwf::waylandpaste::ToString(impl_->portal->LastFailure()) +
                      "); press Ctrl+V to paste");
    return false;
#else
    // Without libdbus-1 the portal cannot be reached; said once per run so
    // the log is not flooded on every dictation.
    static bool logged = false;
    if (!logged) {
        logged = true;
        lwf::Log::Warning("wayland paste: portal backend needs libdbus-1; this build "
                          "pastes manually (press Ctrl+V)");
    }
    return false;
#endif
}

int LinuxTextInjector::ProbeYdotoolDialect() {
    int dialect = ydotool_dialect_.load();
    if (dialect != 0) {
        return dialect;
    }
    lwf::process::Command help;
    help.executable = lwf::waylandpaste::kYdotoolBinary;
    help.args = lwf::waylandpaste::YdotoolKeyHelpArgs();
    const lwf::process::RunResult probed = runner_(help, "", lwf::waylandpaste::kYdotoolTimeoutMs);
    // ydotool 1.0 answers the help with its usage and exits 0; the 0.1
    // release prints a different usage (key names, not keycodes).
    dialect = probed.launched && probed.exit_code == 0 &&
                      lwf::waylandpaste::HelpNamesKeycodeSyntax(probed.output)
                  ? 1
                  : -1;
    ydotool_dialect_.store(dialect);
    return dialect;
}

bool LinuxTextInjector::PasteViaYdotool() {
    const char* socket_env = std::getenv("YDOTOOL_SOCKET");
    const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
    const lwf::waylandpaste::YdotoolAvailability availability = lwf::waylandpaste::ProbeYdotool(
        socket_env != nullptr ? socket_env : "", runtime_dir != nullptr ? runtime_dir : "");
    if (!availability.binary_on_path || !availability.socket_present) {
        // Said once per run: a missing tool is a setup state, not a
        // per-dictation event.
        if (!ydotool_unavailable_logged_) {
            ydotool_unavailable_logged_ = true;
            lwf::Log::Warning(
                std::string("wayland paste: ydotool backend unavailable (") +
                (availability.binary_on_path ? "binary on PATH" : "no ydotool on PATH") + ", " +
                (availability.socket_present
                     ? "daemon socket present"
                     : "no ydotoold socket found (start ydotoold, or set YDOTOOL_SOCKET)") +
                "); pastes fall back to manual (press Ctrl+V)");
        }
        return false;
    }
    if (ProbeYdotoolDialect() < 0) {
        lwf::Log::Warning("wayland paste: the installed ydotool does not document the "
                          "keycode:state syntax of `ydotool key`; ydotool 1.0 or newer is "
                          "required - press Ctrl+V to paste");
        return false;
    }
    lwf::process::Command chord;
    chord.executable = lwf::waylandpaste::kYdotoolBinary;
    chord.args = lwf::waylandpaste::YdotoolKeyArgs();
    const lwf::process::RunResult sent = runner_(chord, "", lwf::waylandpaste::kYdotoolTimeoutMs);
    if (!sent.launched || sent.timed_out || sent.exit_code != 0) {
        lwf::Log::Warning(std::string("wayland paste: ydotool did not send the chord (") +
                          (sent.launched ? (sent.timed_out ? "timed out"
                                                           : "exit " + std::to_string(sent.exit_code))
                                         : sent.error) +
                          "); press Ctrl+V to paste");
        return false;
    }
    lwf::Log::Debug("wayland paste: pasted via ydotool");
    return true;
}

bool LinuxTextInjector::PasteViaXTest() {
#ifdef LWF_HAVE_XTST
    Display* display = impl_->Open();
    if (display == nullptr) {
        return false;
    }
    last_paste_target_terminal_ = FocusedWindowIsTerminal(display);
    const KeyCode control = XKeysymToKeycode(display, XK_Control_L);
    const KeyCode shift = XKeysymToKeycode(display, XK_Shift_L);
    const KeyCode v = XKeysymToKeycode(display, XK_v);
    if (control == 0 || v == 0 || (last_paste_target_terminal_ && shift == 0)) {
        return false;
    }
    XTestFakeKeyEvent(display, control, True, CurrentTime);
    if (last_paste_target_terminal_) {
        XTestFakeKeyEvent(display, shift, True, CurrentTime);
    }
    impl_->TapKey(v);
    if (last_paste_target_terminal_) {
        XTestFakeKeyEvent(display, shift, False, CurrentTime);
    }
    XTestFakeKeyEvent(display, control, False, CurrentTime);
    XSync(display, False);
    return true;
#else
    return false;
#endif
}

void LinuxTextInjector::JoinPendingRestore() {
    if (restore_thread_.joinable()) {
        // A pending restore from an earlier dictation finishes first: on
        // the xclip path it re-reads the clipboard, sees the newer injection
        // is not its own text, and stands down without clobbering anything;
        // on the in-process path it must be done before the selection is
        // owned again (see InjectViaClipboard).
        restore_thread_.join();
    }
}

void LinuxTextInjector::ScheduleRestore(const std::shared_ptr<LinuxSelectionOwner>& owner,
                                        const std::string& saved,
                                        const std::string& injected) {
    if (owner == nullptr) {
        RestoreClipboardLater(saved, injected);
        return;
    }
    JoinPendingRestore();
    if (!restore_async_) {
        // Test seam: run the restore decision inline so it is deterministic.
        RestoreAfterPasteObserved(owner, saved, injected);
        return;
    }
    restore_thread_ = std::thread(
        [this, owner, saved, injected]() { RestoreAfterPasteObserved(owner, saved, injected); });
}

bool LinuxTextInjector::RestoreAfterPasteObserved(
    const std::shared_ptr<LinuxSelectionOwner>& owner, const std::string& saved,
    const std::string& injected) {
    // Issue #63: with the selection owned in-process the paste is
    // observable, so the restore follows it: as soon as the application has
    // requested the text, at the earliest after the policy's minimum elapsed
    // time, and then been quiet for the settle window; at the latest after
    // the configured delay; and never over a copy made elsewhere (the owner
    // loses the selection to the copy; FR-11). The owner's view of the
    // clipboard replaces the readback-and-compare of the timed path. The
    // loop is bounded by the policy itself: at elapsed_ms >= delay_ms it no
    // longer answers Wait. Time comes from restore_clock_ (a seam).
    const std::chrono::steady_clock::time_point paste_time = restore_clock_.now();
    const int delay_ms = restore_delay_ms_.load();
    lwf::x11sel::RestoreDecision decision = lwf::x11sel::RestoreDecision::Wait;
    while (decision == lwf::x11sel::RestoreDecision::Wait) {
        const std::chrono::steady_clock::time_point now = restore_clock_.now();
        const LinuxSelectionOwner::RequestStats stats = owner->RequestsServed();
        const int elapsed_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - paste_time).count());
        int since_last_request = -1;
        if (stats.served > 0) {
            since_last_request = std::max(0, static_cast<int>(std::chrono::duration_cast<
                std::chrono::milliseconds>(now - stats.last).count()));
        }
        decision = lwf::x11sel::DecideRestore(owner->OwnershipHeld(), stats.served, elapsed_ms,
                                              delay_ms, owner->LostToAnotherClient(),
                                              since_last_request);
        if (decision != lwf::x11sel::RestoreDecision::Wait) {
            break;
        }
        restore_clock_.sleep_for(std::chrono::milliseconds(kRestorePollMs));
    }

    if (decision == lwf::x11sel::RestoreDecision::GiveUp) {
        // The owner no longer holds the selection: it can neither observe
        // the paste nor vouch for what the clipboard holds now. A
        // SelectionClear cannot tell a clipboard manager that fetched the
        // dictation and set itself as owner (Klipper, CopyQ) from a copy the
        // user made elsewhere, so the restore degrades to the timed
        // readback-and-compare of the xclip path: after the configured delay
        // - the paste is not observable any more, so the dictation stays
        // available exactly as long as it would have through xclip - the
        // previous text goes back only if the clipboard still holds the
        // dictation (FR-11); only a mismatch there is a copy made elsewhere.
        lwf::Log::Info("x11 clipboard owner lost the selection; using the timed restore");
        owner->Release();
        for (;;) {
            const int elapsed_ms = static_cast<int>(std::chrono::duration_cast<
                std::chrono::milliseconds>(restore_clock_.now() - paste_time).count());
            const int wait_ms = lwf::x11sel::TimedFallbackWaitMs(elapsed_ms, delay_ms);
            if (wait_ms == 0) {
                break;
            }
            restore_clock_.sleep_for(std::chrono::milliseconds(wait_ms));
        }
        return RestoreClipboardIfOurs(saved, injected);
    }

    // Put the previous text back exactly like the timed path: through the
    // clipboard tool, which takes the selection over from the owner.
    const std::string tool = ChooseClipboardTool(Session::X11);
    if (tool.empty()) {
        lwf::Log::Info("no clipboard helper; cannot restore the previous clipboard");
        return false;
    }
    const lwf::process::Command copy = ClipboardCopyCommand(tool);
    const lwf::process::RunResult restored = runner_(copy, saved, kToolTimeoutMs);
    if (!restored.launched || restored.exit_code != 0) {
        // Keep serving rather than dropping the selection: an empty
        // clipboard would lose the dictation as well as the previous text.
        lwf::Log::Info("clipboard restore copy failed");
        return false;
    }
    // The hand-over is complete when the owner receives the SelectionClear;
    // releasing it earlier would leave the clipboard unowned in between.
    for (int waited_ms = 0; waited_ms < kTakeoverWaitMs && owner->OwnershipHeld();
         waited_ms += kRestorePollMs) {
        restore_clock_.sleep_for(std::chrono::milliseconds(kRestorePollMs));
    }
    if (owner->OwnershipHeld()) {
        lwf::Log::Warning("x11 clipboard owner: the restore copy did not take over the "
                          "selection; the dictation stays served in-process");
        return false;
    }
    owner->Release();
    return true;
}

void LinuxTextInjector::RestoreClipboardLater(const std::string& saved,
                                               const std::string& injected) {
    // Best-effort mirror of the Windows restore: give the target app a beat
    // to consume the paste, then put the previous content back - but only
    // after re-reading the clipboard and confirming it still holds our text
    // (FR-11, P1-6/audit H10). The thread is joinable (joined by the
    // destructor and before a new restore is scheduled) so it can safely use
    // the injector's members and never outlives the injector.
    JoinPendingRestore();
    if (!restore_async_) {
        // Test seam: run the restore decision inline so it is deterministic.
        // The configurable settling delay exists only for the real async path.
        RestoreClipboardIfOurs(saved, injected);
        return;
    }
    restore_thread_ = std::thread([this, saved, injected]() {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(restore_delay_ms_.load()));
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
    const lwf::process::Command readback = ClipboardReadbackCommand(tool);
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
