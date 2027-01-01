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

#ifdef LWF_HAVE_XTST
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <X11/extensions/XKB.h>  // XkbUseCoreKbd (W04-2)
#include <X11/extensions/XTest.h>
#include "os/X11WindowChain.h"
#endif

#include <cctype>
#include "core/TextPipeline.h"
#include <chrono>
#include <cstdint>
#include <utility>
#include <vector>

#if defined(LWF_HAVE_SDBUS)
#include <systemd/sd-bus.h>
#endif

namespace {

constexpr int kToolTimeoutMs = 2000;

#ifdef LWF_HAVE_XTST
// The focused window's class chain against the terminal list: the first
// window from the focus upward whose WM_CLASS names a terminal. The walk
// itself is shared with the active-window reader (os/X11WindowChain.h).
bool FocusedWindowIsTerminal(Display* display) {
    Window focused = None;
    int revert_to = 0;
    if (XGetInputFocus(display, &focused, &revert_to) == 0 ||
        focused == None || focused == PointerRoot) {
        return false;
    }
    return lwf::x11::WalkWindowChain(display, focused, [display](Window window) {
        lwf::x11::WindowClassHint hint;
        if (!lwf::x11::ReadWindowClassHint(display, window, hint)) {
            return false;
        }
        std::string names = hint.instance;
        if (!hint.window_class.empty()) {
            if (!names.empty()) names += " ";
            names += hint.window_class;
        }
        return LinuxTextInjector::IsTerminalWindowClass(names);
    });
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

// Clear command that empties the clipboard before placing new dictated text.
lwf::process::Command ClipboardClearCommand(const std::string& tool) {
    lwf::process::Command command;
    command.executable = tool;
    if (tool == "wl-copy") {
        command.args = {"--clear"};
    } else if (tool == "xclip") {
        command.args = {"-selection", "clipboard", "-i"};
    } else if (tool == "xsel") {
        command.args = {"--clipboard", "--clear"};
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

// SECURITY: D-Bus object paths returned from external portal responses must
// stay strictly within the RemoteDesktop portal session namespace and contain
// only valid object-path characters before being passed back over D-Bus.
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

#if defined(LWF_HAVE_SDBUS)
// Native persistent D-Bus backend for org.freedesktop.portal.RemoteDesktop.
// Holds one user-bus connection open across CreateSession, SelectDevices,
// Start, NotifyKeyboardKeycode, and Session.Close so xdg-desktop-portal keeps
// the session alive across dictations.
class SdBusRemoteDesktopPortalBackend final
    : public LinuxTextInjector::IRemoteDesktopPortalBackend {
public:
    SdBusRemoteDesktopPortalBackend() = default;
    ~SdBusRemoteDesktopPortalBackend() override {
        if (bus_ != nullptr) {
            sd_bus_unref(bus_);
            bus_ = nullptr;
        }
    }

    bool Available() const override {
        return EnsureBus() != nullptr;
    }

    LinuxTextInjector::PortalResponse CreateSession(
        const std::string& handle_token, const std::string& session_token) override {
        LinuxTextInjector::PortalResponse resp;
        sd_bus* bus = EnsureBus();
        if (bus == nullptr) {
            resp.error = "failed to open user session D-Bus";
            return resp;
        }

        const std::string expected_path = ExpectedRequestPath(bus, handle_token);
        if (expected_path.empty()) {
            resp.error = "cannot construct portal request object path";
            return resp;
        }

        ResponseWait wait;
        sd_bus_slot* slot = nullptr;
        int rc = sd_bus_match_signal(
            bus, &slot, "org.freedesktop.portal.Desktop", expected_path.c_str(),
            "org.freedesktop.portal.Request", "Response", OnPortalResponse, &wait);
        if (rc < 0) {
            resp.error = "failed to subscribe to Request::Response";
            return resp;
        }

        sd_bus_message* call = nullptr;
        rc = sd_bus_message_new_method_call(
            bus, &call, "org.freedesktop.portal.Desktop",
            "/org/freedesktop/portal/desktop",
            "org.freedesktop.portal.RemoteDesktop", "CreateSession");
        if (rc >= 0) {
            rc = sd_bus_message_open_container(call, 'a', "{sv}");
            if (rc >= 0) {
                rc = AppendDictString(call, "handle_token", handle_token);
            }
            if (rc >= 0) {
                rc = AppendDictString(call, "session_handle_token", session_token);
            }
            if (rc >= 0) {
                rc = sd_bus_message_close_container(call);
            }
        }
        if (rc < 0) {
            if (call != nullptr) sd_bus_message_unref(call);
            sd_bus_slot_unref(slot);
            resp.error = "failed to build CreateSession D-Bus message";
            return resp;
        }

        resp = CallAndAwait(bus, call, slot, wait, /*timeout_ms=*/10000);
        sd_bus_message_unref(call);
        sd_bus_slot_unref(slot);
        return resp;
    }

    LinuxTextInjector::PortalResponse SelectDevices(
        const std::string& session_handle, const std::string& handle_token) override {
        LinuxTextInjector::PortalResponse resp;
        sd_bus* bus = EnsureBus();
        if (bus == nullptr) {
            resp.error = "failed to open user session D-Bus";
            return resp;
        }

        const std::string expected_path = ExpectedRequestPath(bus, handle_token);
        if (expected_path.empty()) {
            resp.error = "cannot construct portal request object path";
            return resp;
        }

        ResponseWait wait;
        sd_bus_slot* slot = nullptr;
        int rc = sd_bus_match_signal(
            bus, &slot, "org.freedesktop.portal.Desktop", expected_path.c_str(),
            "org.freedesktop.portal.Request", "Response", OnPortalResponse, &wait);
        if (rc < 0) {
            resp.error = "failed to subscribe to Request::Response";
            return resp;
        }

        sd_bus_message* call = nullptr;
        rc = sd_bus_message_new_method_call(
            bus, &call, "org.freedesktop.portal.Desktop",
            "/org/freedesktop/portal/desktop",
            "org.freedesktop.portal.RemoteDesktop", "SelectDevices");
        if (rc >= 0) {
            rc = sd_bus_message_append(call, "o", session_handle.c_str());
        }
        if (rc >= 0) {
            rc = sd_bus_message_open_container(call, 'a', "{sv}");
            if (rc >= 0) {
                rc = AppendDictString(call, "handle_token", handle_token);
            }
            if (rc >= 0) {
                // types = 1 requests keyboard input only.
                rc = AppendDictUint32(call, "types", 1u);
            }
            if (rc >= 0) {
                rc = sd_bus_message_close_container(call);
            }
        }
        if (rc < 0) {
            if (call != nullptr) sd_bus_message_unref(call);
            sd_bus_slot_unref(slot);
            resp.error = "failed to build SelectDevices D-Bus message";
            return resp;
        }

        resp = CallAndAwait(bus, call, slot, wait, /*timeout_ms=*/10000);
        sd_bus_message_unref(call);
        sd_bus_slot_unref(slot);
        return resp;
    }

    LinuxTextInjector::PortalResponse Start(
        const std::string& session_handle, const std::string& handle_token) override {
        LinuxTextInjector::PortalResponse resp;
        sd_bus* bus = EnsureBus();
        if (bus == nullptr) {
            resp.error = "failed to open user session D-Bus";
            return resp;
        }

        const std::string expected_path = ExpectedRequestPath(bus, handle_token);
        if (expected_path.empty()) {
            resp.error = "cannot construct portal request object path";
            return resp;
        }

        ResponseWait wait;
        sd_bus_slot* slot = nullptr;
        int rc = sd_bus_match_signal(
            bus, &slot, "org.freedesktop.portal.Desktop", expected_path.c_str(),
            "org.freedesktop.portal.Request", "Response", OnPortalResponse, &wait);
        if (rc < 0) {
            resp.error = "failed to subscribe to Request::Response";
            return resp;
        }

        sd_bus_message* call = nullptr;
        rc = sd_bus_message_new_method_call(
            bus, &call, "org.freedesktop.portal.Desktop",
            "/org/freedesktop/portal/desktop",
            "org.freedesktop.portal.RemoteDesktop", "Start");
        if (rc >= 0) {
            rc = sd_bus_message_append(call, "os", session_handle.c_str(), "");
        }
        if (rc >= 0) {
            rc = sd_bus_message_open_container(call, 'a', "{sv}");
            if (rc >= 0) {
                rc = AppendDictString(call, "handle_token", handle_token);
            }
            if (rc >= 0) {
                rc = sd_bus_message_close_container(call);
            }
        }
        if (rc < 0) {
            if (call != nullptr) sd_bus_message_unref(call);
            sd_bus_slot_unref(slot);
            resp.error = "failed to build Start D-Bus message";
            return resp;
        }

        // Allow extra time for interactive compositor permission dialog.
        resp = CallAndAwait(bus, call, slot, wait, /*timeout_ms=*/30000);
        sd_bus_message_unref(call);
        sd_bus_slot_unref(slot);
        return resp;
    }

    LinuxTextInjector::PortalResponse NotifyKeyboardKeycode(
        const std::string& session_handle, int keycode, bool pressed) override {
        LinuxTextInjector::PortalResponse resp;
        sd_bus* bus = EnsureBus();
        if (bus == nullptr) {
            resp.error = "failed to open user session D-Bus";
            return resp;
        }

        sd_bus_message* call = nullptr;
        int rc = sd_bus_message_new_method_call(
            bus, &call, "org.freedesktop.portal.Desktop",
            "/org/freedesktop/portal/desktop",
            "org.freedesktop.portal.RemoteDesktop", "NotifyKeyboardKeycode");
        if (rc >= 0) {
            rc = sd_bus_message_append(call, "o", session_handle.c_str());
        }
        if (rc >= 0) {
            rc = sd_bus_message_open_container(call, 'a', "{sv}");
            if (rc >= 0) {
                rc = sd_bus_message_close_container(call);
            }
        }
        if (rc >= 0) {
            rc = sd_bus_message_append(call, "iu", static_cast<int32_t>(keycode),
                                       static_cast<uint32_t>(pressed ? 1u : 0u));
        }
        if (rc < 0) {
            if (call != nullptr) sd_bus_message_unref(call);
            resp.error = "failed to build NotifyKeyboardKeycode D-Bus message";
            return resp;
        }

        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message* reply = nullptr;
        rc = sd_bus_call(bus, call, /*usec=*/5000000, &error, &reply);
        sd_bus_message_unref(call);
        if (reply != nullptr) {
            sd_bus_message_unref(reply);
        }
        if (rc < 0) {
            resp.error = error.message != nullptr ? error.message
                                                  : "NotifyKeyboardKeycode call failed";
            sd_bus_error_free(&error);
            return resp;
        }
        sd_bus_error_free(&error);
        resp.ok = true;
        resp.response_code = 0;
        return resp;
    }

    void CloseSession(const std::string& session_handle) override {
        if (bus_ == nullptr || session_handle.empty()) {
            return;
        }
        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message* reply = nullptr;
        (void)sd_bus_call_method(bus_, "org.freedesktop.portal.Desktop",
                                 session_handle.c_str(),
                                 "org.freedesktop.portal.Session", "Close",
                                 &error, &reply, "");
        if (reply != nullptr) {
            sd_bus_message_unref(reply);
        }
        sd_bus_error_free(&error);
    }

private:
    struct ResponseWait {
        bool received = false;
        std::uint32_t response_code = 2;
        std::string session_handle;
    };

    sd_bus* EnsureBus() const {
        if (bus_ != nullptr && sd_bus_is_open(bus_) == 0) {
            sd_bus_unref(bus_);
            bus_ = nullptr;
        }
        if (bus_ != nullptr) {
            return bus_;
        }
        if (sd_bus_open_user(&bus_) < 0) {
            bus_ = nullptr;
        }
        return bus_;
    }

    static std::string ExpectedRequestPath(sd_bus* bus, const std::string& token) {
        const char* unique = nullptr;
        if (sd_bus_get_unique_name(bus, &unique) < 0 || unique == nullptr) {
            return std::string();
        }
        std::string sender(unique);
        if (!sender.empty() && sender[0] == ':') {
            sender.erase(sender.begin());
        }
        for (char& ch : sender) {
            if (ch == '.') {
                ch = '_';
            }
        }
        return "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
    }

    static int AppendDictString(sd_bus_message* msg, const char* key,
                                const std::string& value) {
        int rc = sd_bus_message_open_container(msg, 'e', "sv");
        if (rc >= 0) rc = sd_bus_message_append(msg, "s", key);
        if (rc >= 0) rc = sd_bus_message_open_container(msg, 'v', "s");
        if (rc >= 0) rc = sd_bus_message_append(msg, "s", value.c_str());
        if (rc >= 0) rc = sd_bus_message_close_container(msg);
        if (rc >= 0) rc = sd_bus_message_close_container(msg);
        return rc;
    }

    static int AppendDictUint32(sd_bus_message* msg, const char* key, uint32_t value) {
        int rc = sd_bus_message_open_container(msg, 'e', "sv");
        if (rc >= 0) rc = sd_bus_message_append(msg, "s", key);
        if (rc >= 0) rc = sd_bus_message_open_container(msg, 'v', "u");
        if (rc >= 0) rc = sd_bus_message_append(msg, "u", value);
        if (rc >= 0) rc = sd_bus_message_close_container(msg);
        if (rc >= 0) rc = sd_bus_message_close_container(msg);
        return rc;
    }

    static int OnPortalResponse(sd_bus_message* msg, void* userdata, sd_bus_error*) {
        auto* wait = static_cast<ResponseWait*>(userdata);
        uint32_t code = 2;
        if (sd_bus_message_read(msg, "u", &code) < 0) {
            wait->received = true;
            wait->response_code = 2;
            return 0;
        }
        wait->response_code = code;
        if (sd_bus_message_enter_container(msg, 'a', "{sv}") >= 0) {
            while (sd_bus_message_enter_container(msg, 'e', "sv") > 0) {
                const char* key = nullptr;
                if (sd_bus_message_read(msg, "s", &key) > 0 && key != nullptr &&
                    std::string(key) == "session_handle") {
                    const char* contents = nullptr;
                    char type = 0;
                    if (sd_bus_message_peek_type(msg, &type, &contents) > 0 &&
                        type == 'v' && contents != nullptr &&
                        (contents[0] == 's' || contents[0] == 'o')) {
                        if (sd_bus_message_enter_container(msg, 'v', contents) >= 0) {
                            const char* handle = nullptr;
                            if (sd_bus_message_read(msg, contents, &handle) > 0 &&
                                handle != nullptr) {
                                wait->session_handle = handle;
                            }
                            sd_bus_message_exit_container(msg);
                        }
                    } else {
                        sd_bus_message_skip(msg, "v");
                    }
                } else {
                    sd_bus_message_skip(msg, "v");
                }
                sd_bus_message_exit_container(msg);
            }
            sd_bus_message_exit_container(msg);
        }
        wait->received = true;
        return 0;
    }

    static LinuxTextInjector::PortalResponse CallAndAwait(
        sd_bus* bus, sd_bus_message* call, sd_bus_slot* /*slot*/,
        ResponseWait& wait, int timeout_ms) {
        LinuxTextInjector::PortalResponse resp;
        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message* reply = nullptr;
        int rc = sd_bus_call(bus, call, /*usec=*/5000000, &error, &reply);
        if (reply != nullptr) {
            sd_bus_message_unref(reply);
        }
        if (rc < 0) {
            resp.error = error.message != nullptr ? error.message : "portal call failed";
            sd_bus_error_free(&error);
            return resp;
        }
        sd_bus_error_free(&error);

        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!wait.received) {
            rc = sd_bus_process(bus, nullptr);
            if (rc < 0) {
                resp.error = "error while processing D-Bus events";
                return resp;
            }
            if (rc > 0) {
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                resp.error = "timed out waiting for portal Request::Response";
                return resp;
            }
            const uint64_t wait_us = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(deadline - now)
                    .count());
            rc = sd_bus_wait(bus, wait_us);
            if (rc < 0 && rc != -EINTR) {
                resp.error = "sd_bus_wait failed";
                return resp;
            }
        }

        resp.response_code = wait.response_code;
        resp.session_handle = wait.session_handle;
        resp.ok = (wait.response_code == 0);
        return resp;
    }

    mutable sd_bus* bus_ = nullptr;
};
#endif  // LWF_HAVE_SDBUS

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
};

LinuxTextInjector::LinuxTextInjector()
    : impl_(new Impl), runner_(lwf::process::RealRunner()),
      focus_probe_(ResolveFocusedWindowOwner),
      selection_owner_factory_(DefaultSelectionOwnerFactory()) {
#if defined(LWF_HAVE_SDBUS)
    portal_backend_ = std::make_unique<SdBusRemoteDesktopPortalBackend>();
#endif
}

LinuxTextInjector::~LinuxTextInjector() {
    // A pending restore may still be waiting for the paste or the delay;
    // join it so the thread never touches a destroyed injector (or its
    // runner/notifier) and so the in-process owner it may hold is released
    // only after the thread is gone.
    if (restore_thread_.joinable()) {
        restore_thread_.join();
    }
    ClosePortalSession();
    delete impl_;
}

void LinuxTextInjector::SetPortalBackend(
    std::unique_ptr<IRemoteDesktopPortalBackend> backend) {
    ClosePortalSession();
    portal_backend_ = std::move(backend);
}

void LinuxTextInjector::ClosePortalSession() {
    if (!active_portal_session_.empty()) {
        if (portal_backend_ != nullptr) {
            portal_backend_->CloseSession(active_portal_session_);
        }
        active_portal_session_.clear();
    }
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

void LinuxTextInjector::SetInjectionOptionsProvider(std::function<InjectionOptions()> provider) {
    options_provider_ = std::move(provider);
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
    const bool has_plain_text = HasPlainTextClipboardTarget(targets);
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
        // Browsers, Electron apps, VS Code, Firefox, and office editors routinely
        // attach rich-text or vendor metadata companions alongside plain text
        // when copying ordinary text. Permit those companions when plain text is
        // present, while still blocking genuine binary/file payloads (image/*,
        // text/uri-list, x-special/gnome-copied-files, etc.) and rich-only
        // clipboards with no plain-text representation.
        if (has_plain_text) {
            const bool is_rich_text_companion =
                target == "text/html" || target.rfind("text/html;", 0) == 0 ||
                target == "text/rtf" || target.rfind("text/rtf;", 0) == 0 ||
                target == "text/richtext" || target.rfind("text/richtext;", 0) == 0 ||
                target == "application/rtf" || target.rfind("application/rtf;", 0) == 0 ||
                target == "text/markdown" || target.rfind("text/markdown;", 0) == 0 ||
                target.rfind("text/_moz_", 0) == 0 ||
                target.rfind("chromium/", 0) == 0 ||
                target.rfind("org.chromium.", 0) == 0 ||
                target == "vscode-editor-data" ||
                target.rfind("text/x-vscode-", 0) == 0 ||
                target.rfind("application/x-qt-windows-mime", 0) == 0 ||
                target.rfind("application/x-gtk-", 0) == 0 ||
                target.rfind("application/x-kde-", 0) == 0 ||
                target == "gtk_text_buffer_contents" ||
                target.rfind("text/x-libreoffice-", 0) == 0 ||
                target.rfind("application/x-openoffice-", 0) == 0 ||
                target.rfind("application/x-libreoffice-", 0) == 0;
            if (is_rich_text_companion) {
                continue;
            }
        }
        // Includes image/*, text/uri-list (copied files/URLs), rich-only text/html,
        // and unknown binary/vendor clipboard formats.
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
    bool portal_available, bool ydotool_available) {
    if (portal_available) {
        return WaylandPasteBackend::RemoteDesktopPortal;
    }
    if (ydotool_available) {
        return WaylandPasteBackend::Ydotool;
    }
    return WaylandPasteBackend::ClipboardOnly;
}

bool LinuxTextInjector::IsValidPortalSessionHandle(const std::string& path) {
    return IsSafePortalSessionPath(path);
}

bool LinuxTextInjector::IsPortalResponseDenied(std::uint32_t response_code) {
    // XDG Desktop Portal Request::Response codes:
    //   0 = success, 1 = cancelled by user, 2 = ended/denied.
    return response_code == 1u || response_code == 2u;
}

bool LinuxTextInjector::IsPortalPermissionDenied(const PortalResponse& response) {
    if (response.ok) {
        return false;
    }
    if (response.error.empty() && IsPortalResponseDenied(response.response_code)) {
        return true;
    }
    const std::string lower = ToLowerAscii(response.error);
    return lower.find("accessdenied") != std::string::npos ||
           lower.find("notallowed") != std::string::npos ||
           lower.find("permission denied") != std::string::npos ||
           lower.find("permissiondenied") != std::string::npos ||
           lower.find("cancelled") != std::string::npos ||
           lower.find("canceled") != std::string::npos;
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

namespace {
std::string TitleCaseChord(const std::string& chord);
}  // namespace

void LinuxTextInjector::InjectViaClipboard(const std::string& text,
                                           const std::string& requested_chord) {
    const Session session = DetectSession();
    // The chord for the manual-paste hint when XTest cannot press it; the X11
    // path refines it with the focused window's class in PasteViaXTest.
    last_paste_chord_ = ResolvePasteChord(requested_chord, false);
    const std::string tool = ChooseClipboardTool(session);
    if (tool.empty()) {
        throw InjectionException(
            ErrorCode::InjectFailed,
            "no clipboard helper found (install wl-clipboard or xclip)");
    }

    const bool auto_clear = auto_clear_clipboard_.load();
    const lwf::process::Command targets_command = ClipboardTargetsCommand(tool);
    std::string available_targets;
    bool inspection_ok = false;

    if (targets_command.executable.empty() ||
        !lwf::process::Exists(targets_command.executable)) {
        if (!auto_clear) {
            throw InjectionException(
                ErrorCode::ClipboardBusy,
                "cannot inspect clipboard formats safely (install xclip or wl-clipboard); "
                "refusing to overwrite existing clipboard contents");
        }
        lwf::Log::Info("clipboard format inspection unavailable; auto-clearing clipboard before paste");
    } else {
        const lwf::process::RunResult targets =
            runner_(targets_command, "", kToolTimeoutMs);
        if (!targets.launched) {
            if (!auto_clear) {
                throw InjectionException(
                    ErrorCode::ClipboardBusy,
                    targets.timed_out
                        ? "clipboard format inspection timed out; refusing to overwrite clipboard"
                        : "could not launch clipboard format inspection; refusing to overwrite clipboard");
            }
            lwf::Log::Warning(
                std::string("clipboard format inspection failed (") +
                (targets.error.empty() ? "not launched" : targets.error) +
                "); auto-clearing clipboard before paste");
        } else {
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
                if (!auto_clear) {
                    throw InjectionException(
                        ErrorCode::ClipboardBusy,
                        "could not inspect existing clipboard formats; refusing to overwrite clipboard");
                }
                lwf::Log::Warning(
                    "clipboard format inspection exited with code " +
                    std::to_string(targets.exit_code) +
                    "; auto-clearing clipboard before paste");
            } else {
                available_targets =
                    (empty_wayland_clipboard || empty_x11_clipboard) ? std::string() : targets.output;
                inspection_ok = true;
            }
        }
    }

    const bool has_non_text = inspection_ok && HasNonTextClipboardTargets(available_targets);
    if (has_non_text) {
        if (!auto_clear) {
            throw InjectionException(
                ErrorCode::ClipboardBusy,
                "clipboard contains non-plain-text data (for example an image or copied file); "
                "clear it before dictating so its contents are preserved");
        }
        lwf::Log::Info("clipboard contains non-plain-text data; auto-clearing clipboard before paste");
    }

    const bool has_previous_text =
        inspection_ok && !has_non_text && HasPlainTextClipboardTarget(available_targets);
    const lwf::process::Command readback = ClipboardReadbackCommand(tool);
    std::string previous;
    bool had_previous = false;
    if (has_previous_text) {
        if (readback.executable.empty() || !lwf::process::Exists(readback.executable)) {
            if (!auto_clear) {
                throw InjectionException(
                    ErrorCode::ClipboardBusy,
                    "cannot preserve the current text clipboard; refusing to replace it");
            }
        } else {
            const lwf::process::RunResult saved = runner_(readback, "", kToolTimeoutMs);
            if (!saved.launched || saved.exit_code != 0) {
                if (!auto_clear) {
                    throw InjectionException(
                        ErrorCode::ClipboardBusy,
                        "could not save the current text clipboard; refusing to replace it");
                }
                lwf::Log::Warning("could not save previous clipboard text; continuing with auto-clear");
            } else {
                previous = saved.output;
                had_previous = true;
            }
        }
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
        if (auto_clear) {
            const lwf::process::Command clear = ClipboardClearCommand(tool);
            if (!clear.executable.empty()) {
                const lwf::process::RunResult cleared = runner_(clear, "", kToolTimeoutMs);
                if (!cleared.launched || cleared.exit_code != 0) {
                    lwf::Log::Warning(
                        "clipboard auto-clear failed (" +
                        (cleared.error.empty() ? ("exit " + std::to_string(cleared.exit_code))
                                               : cleared.error) +
                        "); proceeding with clipboard copy");
                }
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
    }

    if (inject_delay_ms_ > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(inject_delay_ms_));
    }

#ifdef LWF_HAVE_XTST
    if (session == Session::X11 && PasteViaXTest(requested_chord)) {
        last_outcome_.store(InjectionOutcome::Delivered);
        if (had_previous) {
            ScheduleRestore(owner, previous, text);
        }
        return;
    }
#else
    (void)requested_chord;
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
            notifier_->Notify(
                "Dictation ready",
                paste.portal_denied
                    ? "Press Ctrl+V to paste (portal permission denied)"
                    : "Press Ctrl+V to paste (auto-paste unavailable)",
                5000);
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
        notifier_->Notify("Dictation ready", "Press " + TitleCaseChord(last_paste_chord_) + " to paste",
                          5000);
    }
    if (had_previous) {
        ScheduleRestore(owner, previous, text);
    }
}

LinuxTextInjector::WaylandPasteResult LinuxTextInjector::PasteViaRemoteDesktopPortal() {
    WaylandPasteResult result;
    if (portal_backend_ == nullptr || !portal_backend_->Available()) {
        result.detail = "XDG RemoteDesktop portal backend is unavailable";
        return result;
    }

    if (active_portal_session_.empty()) {
        const std::string seq = std::to_string(++portal_seq_);
        const PortalResponse created =
            portal_backend_->CreateSession("lwf_create_" + seq, "lwf_session_" + seq);
        if (!created.ok) {
            result.portal_denied = IsPortalPermissionDenied(created);
            result.detail = result.portal_denied
                                ? "XDG RemoteDesktop portal denied CreateSession"
                                : ("XDG RemoteDesktop portal CreateSession failed" +
                                   (created.error.empty() ? "" : (": " + created.error)));
            return result;
        }

        if (!IsValidPortalSessionHandle(created.session_handle)) {
            result.detail = "XDG RemoteDesktop portal did not return a valid session handle";
            return result;
        }
        const std::string session_handle = created.session_handle;

        const PortalResponse selected =
            portal_backend_->SelectDevices(session_handle, "lwf_select_" + seq);
        if (!selected.ok) {
            portal_backend_->CloseSession(session_handle);
            result.portal_denied = IsPortalPermissionDenied(selected);
            result.detail = result.portal_denied
                                ? "XDG RemoteDesktop portal denied keyboard access in SelectDevices"
                                : ("XDG RemoteDesktop portal SelectDevices failed" +
                                   (selected.error.empty() ? "" : (": " + selected.error)));
            return result;
        }

        const PortalResponse started =
            portal_backend_->Start(session_handle, "lwf_start_" + seq);
        if (!started.ok) {
            portal_backend_->CloseSession(session_handle);
            result.portal_denied = IsPortalPermissionDenied(started);
            result.detail = result.portal_denied
                                ? "XDG RemoteDesktop portal session was denied or cancelled"
                                : ("XDG RemoteDesktop portal Start failed" +
                                   (started.error.empty() ? "" : (": " + started.error)));
            return result;
        }

        active_portal_session_ = session_handle;
    }

    // Send Ctrl+V via evdev keycodes. Track pressed state so a mid-chord
    // failure always attempts best-effort releases (never leave Ctrl stuck),
    // and close the session so the next dictation starts cleanly.
    const PortalResponse ctrl_down =
        portal_backend_->NotifyKeyboardKeycode(active_portal_session_, kEvdevLeftCtrl, true);
    if (!ctrl_down.ok) {
        result.portal_denied = IsPortalPermissionDenied(ctrl_down);
        result.detail = "XDG RemoteDesktop portal rejected Ctrl key-down";
        ClosePortalSession();
        return result;
    }

    const PortalResponse v_down =
        portal_backend_->NotifyKeyboardKeycode(active_portal_session_, kEvdevKeyV, true);
    if (!v_down.ok) {
        result.portal_denied = IsPortalPermissionDenied(v_down);
        (void)portal_backend_->NotifyKeyboardKeycode(active_portal_session_, kEvdevLeftCtrl,
                                                     false);
        result.detail = "XDG RemoteDesktop portal rejected V key-down";
        ClosePortalSession();
        return result;
    }

    const PortalResponse v_up =
        portal_backend_->NotifyKeyboardKeycode(active_portal_session_, kEvdevKeyV, false);
    const PortalResponse ctrl_up =
        portal_backend_->NotifyKeyboardKeycode(active_portal_session_, kEvdevLeftCtrl, false);
    if (!v_up.ok || !ctrl_up.ok) {
        result.detail = "XDG RemoteDesktop portal failed while releasing Ctrl+V";
        ClosePortalSession();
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
    const bool has_portal = portal_backend_ != nullptr && portal_backend_->Available();
    const bool has_ydotool = lwf::process::Exists("ydotool");
    const WaylandPasteBackend primary = ChooseWaylandPasteBackend(has_portal, has_ydotool);
    if (primary == WaylandPasteBackend::ClipboardOnly) {
        return WaylandPasteResult{
            false, WaylandPasteBackend::ClipboardOnly, false,
            "neither XDG RemoteDesktop portal (libsystemd/sd-bus) nor ydotool is available; "
            "rebuild with libsystemd-dev or install ydotool, or press Ctrl+V manually"};
    }

    std::string portal_error;
    if (has_portal) {
        const WaylandPasteResult portal = PasteViaRemoteDesktopPortal();
        if (portal.pasted) {
            return portal;
        }
        // SECURITY: explicit user/compositor denial MUST NOT fall through to
        // ydotool (/dev/uinput), which would bypass compositor consent.
        if (portal.portal_denied) {
            return WaylandPasteResult{
                false, WaylandPasteBackend::ClipboardOnly, true,
                portal.detail + " (press Ctrl+V manually)"};
        }
        portal_error = portal.detail;
    }

    if (has_ydotool) {
        WaylandPasteResult ydotool = PasteViaYdotool();
        if (ydotool.pasted) {
            return ydotool;
        }
        std::string combined = portal_error.empty() ? ydotool.detail
                                                    : (portal_error + "; " + ydotool.detail);
        return WaylandPasteResult{false, WaylandPasteBackend::ClipboardOnly, false, combined};
    }

    return WaylandPasteResult{
        false, WaylandPasteBackend::ClipboardOnly, false,
        portal_error + " (install ydotool as a fallback or press Ctrl+V manually)"};
}

LinuxTextInjector::ParsedPasteChord LinuxTextInjector::ParsePasteChord(const std::string& chord) {
    ParsedPasteChord parsed;
    if (chord.empty()) {
        parsed.empty = true;
        return parsed;
    }
    std::size_t pos = 0;
    for (;;) {
        const std::size_t plus = chord.find('+', pos);
        std::string token =
            chord.substr(pos, plus == std::string::npos ? std::string::npos : plus - pos);
        std::transform(token.begin(), token.end(), token.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (token == "ctrl") {
            parsed.ctrl = true;
        } else if (token == "shift") {
            parsed.shift = true;
        } else if (token == "alt") {
            parsed.alt = true;
        } else if (token == "v") {
            // The default paste key; pressing it is implied by every chord.
        } else {
            parsed.unknown_token = true;
        }
        if (plus == std::string::npos) {
            break;
        }
        pos = plus + 1;
    }
    return parsed;
}

std::string LinuxTextInjector::ResolvePasteChord(const std::string& requested,
                                                 bool focused_is_terminal) {
    const ParsedPasteChord parsed = ParsePasteChord(requested);
    if (parsed.empty || parsed.unknown_token) {
        return focused_is_terminal ? "ctrl+shift+v" : "ctrl+v";
    }
    return requested;
}

bool LinuxTextInjector::PasteViaXTest(const std::string& requested_chord) {
#ifdef LWF_HAVE_XTST
    Display* display = impl_->Open();
    if (display == nullptr) {
        return false;
    }
    const ParsedPasteChord requested = ParsePasteChord(requested_chord);
    // A usable profile chord replaces the terminal-aware default; only
    // without one does the focused window's class decide (issue #87).
    const bool terminal =
        (requested.empty || requested.unknown_token) && FocusedWindowIsTerminal(display);
    last_paste_chord_ = ResolvePasteChord(requested_chord, terminal);
    const ParsedPasteChord chord = ParsePasteChord(last_paste_chord_);

    // Modifiers in press order, released in reverse after the key tap.
    std::vector<KeyCode> held;
    const std::pair<bool, KeySym> modifiers[] = {
        {chord.ctrl, XK_Control_L}, {chord.shift, XK_Shift_L}, {chord.alt, XK_Alt_L}};
    for (const auto& modifier : modifiers) {
        if (!modifier.first) {
            continue;
        }
        const KeyCode keycode = XKeysymToKeycode(display, modifier.second);
        if (keycode == 0) {
            return false;
        }
        held.push_back(keycode);
    }
    const KeyCode key = XKeysymToKeycode(display, XK_v);
    if (key == 0) {
        return false;
    }
    for (const KeyCode keycode : held) {
        XTestFakeKeyEvent(display, keycode, True, CurrentTime);
    }
    impl_->TapKey(key);
    for (auto it = held.rbegin(); it != held.rend(); ++it) {
        XTestFakeKeyEvent(display, *it, False, CurrentTime);
    }
    XSync(display, False);
    return true;
#else
    (void)requested_chord;
    return false;
#endif
}

namespace {

// "ctrl+shift+v" -> "Ctrl+Shift+V" for the manual-paste hint.
std::string TitleCaseChord(const std::string& chord) {
    std::string out;
    std::size_t pos = 0;
    for (;;) {
        const std::size_t plus = chord.find('+', pos);
        std::string token =
            chord.substr(pos, plus == std::string::npos ? std::string::npos : plus - pos);
        if (!token.empty()) {
            token[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(token[0])));
            std::transform(token.begin() + 1, token.end(), token.begin() + 1, [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
        }
        if (!out.empty()) {
            out += "+";
        }
        out += token;
        if (plus == std::string::npos) {
            break;
        }
        pos = plus + 1;
    }
    return out;
}

}  // namespace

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
    // Issue #87: the target window's delivery options decide the paste chord
    // and the newline policy for this dictation. Joined text carries no line
    // break, so the typing path can deliver it (and nothing is ever sent as
    // Return); whitespace-only text after joining delivers nothing. The
    // ternary yields an lvalue on both arms, so "keep" (the default) hands
    // on the transcript itself: one allocation on the join path, none on
    // the keep path, where a temporary would copy the whole transcript.
    InjectionOptions options;
    if (options_provider_) {
        options = options_provider_();
    }
    std::string joined;
    const std::string& delivered =
        options.join_lines ? (joined = TextPipeline::NormalizeWhitespace(text)) : text;
    if (delivered.empty()) {
        return;
    }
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
    if (session == Session::X11 && InjectViaTyping(delivered)) {
        last_outcome_.store(InjectionOutcome::Delivered);
        return;
    }
    lwf::Log::Debug(session == Session::X11
                        ? "direct typing unavailable; using clipboard path"
                        : "wayland session; using clipboard path");
#else
    lwf::Log::Debug("built without XTest; using clipboard path");
#endif
    InjectViaClipboard(delivered, options.paste_chord);
}
