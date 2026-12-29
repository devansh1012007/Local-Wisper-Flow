#include "core/IActiveWindow.h"
#include "core/Log.h"
#include "os/ActiveWindow.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#ifdef LWF_HAVE_X11
#include <X11/Xlib.h>
#include "os/X11ErrorTrap.h"
#include "os/X11WindowChain.h"
#endif
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#endif

#include <algorithm>

namespace {

}

#ifdef _WIN32

class WindowsActiveWindow : public IActiveWindow {
public:
    ActiveWindowInfo Get() override {
        ActiveWindowInfo info;
        HWND foreground = GetForegroundWindow();
        if (foreground == nullptr) {
            return info;
        }
        wchar_t title[512];
        const int title_len = GetWindowTextW(foreground, title, 512);
        if (title_len > 0) {
            const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, title, title_len, nullptr, 0,
                                                     nullptr, nullptr);
            if (utf8_len > 0) {
                std::string utf8(static_cast<std::size_t>(utf8_len), '\0');
                WideCharToMultiByte(CP_UTF8, 0, title, title_len, &utf8[0], utf8_len, nullptr,
                                    nullptr);
                info.window_title = std::move(utf8);
            }
        }

        DWORD process_id = 0;
        GetWindowThreadProcessId(foreground, &process_id);
        if (process_id == 0) {
            return info;
        }
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
        if (process == nullptr) {
            return info;
        }
        wchar_t path[1024];
        DWORD path_size = 1024;
        if (QueryFullProcessImageNameW(process, 0, path, &path_size) && path_size > 0) {
            std::wstring wide(path, path_size);
            const std::size_t slash = wide.find_last_of(L"/\\");
            const std::wstring name =
                slash == std::wstring::npos ? wide : wide.substr(slash + 1);
            const int utf8_len = WideCharToMultiByte(
                CP_UTF8, 0, name.c_str(), static_cast<int>(name.size()), nullptr, 0, nullptr,
                nullptr);
            if (utf8_len > 0) {
                std::string utf8(static_cast<std::size_t>(utf8_len), '\0');
                WideCharToMultiByte(CP_UTF8, 0, name.c_str(), static_cast<int>(name.size()),
                                    &utf8[0], utf8_len, nullptr, nullptr);
                info.process_name = std::move(utf8);
            }
        }
        CloseHandle(process);
        return info;
    }
};

IActiveWindow* CreateActiveWindow() {
    static WindowsActiveWindow instance;
    return &instance;
}

#else

long ParseRealUidFromProcStatus(const std::string& proc_status) {
    // /proc/<pid>/status carries four uids on one tab-separated line:
    //   Uid:\t<real>\t<effective>\t<saved>\t<fs>
    // The window owner is the real uid of the process that created it.
    std::istringstream lines(proc_status);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.rfind("Uid:", 0) == 0) {
            std::istringstream fields(line.substr(4));
            long uid = -1;
            if (fields >> uid) {
                return uid;
            }
            return -1;
        }
    }
    return -1;
}

#ifdef LWF_HAVE_X11

namespace {

// W04-1 (post-fix review): the FR-09 focus probe runs once per dictation,
// and the window XID it reads from _NET_ACTIVE_WINDOW (or the
// XGetInputFocus reply) can be destroyed before the _NET_WM_PID read
// below names it. Xlib reports that BadWindow asynchronously through the
// PROCESS-WIDE error handler, and the default handler prints to stderr and
// calls exit(1) - killing the daemon mid-dictation. This is the same shape
// as the listener's grab-scoped trap (LinuxHotkeyListener.cpp): record
// and continue for the probe's own connection, delegate everything else so
// overlapping traps keep their own errors (the W04-3 chained handler does
// the same in the other direction). The engine thread is this probe's only
// caller, so the state below has a single writer at a time.
//
// FD2 (RV-FD N1/N2/N3): the trap LIFECYCLE is managed by the shared
// lwf::x11trap::X11ErrorTrap (os/X11ErrorTrap.h). The per-user globals for
// the owner display and the previous handler are gone with it: the guard's
// registry owns that bookkeeping under one process-wide mutex (serialized
// install/restore, LIFO-disciplined, cross-thread reads race-free), its
// delegation walks the live open-trap chain instead of captured pointers
// (a closed layer is skipped, never called), and a bottom-out at Xlib's
// DEFAULT handler is recorded on the trap's foreign flag instead of
// exiting. There is no null "previous" to branch on: XSetErrorHandler's
// first return in a process is the DEFAULT handler's pointer (RV-FD,
// live-verified against libX11 1.8.12), so the old null-check branch was
// dead code and the comments' "never exit(1) for another connection's
// error" promise did not hold as implemented.
struct ProbeErrorState {
    bool bad_window = false;  // the focused XID died mid-probe
    bool other = false;       // anything else the probe triggered
};
ProbeErrorState g_probe_errors;

int ProbeErrorHandler(Display* display, XErrorEvent* event) {
    if (!lwf::x11trap::X11ErrorTrap::OwnsDisplay(&ProbeErrorHandler, display)) {
        // Not ours: an error from another connection (the listener's grab
        // burst on its worker thread, the injector's typing display)
        // arrived while this trap was the globally installed handler. The
        // guard walks it down the open-trap chain so its owner still sees
        // it; an error no open trap owns is recorded by the guard
        // (ForeignErrorRecorded, FD2/N1) and swallowed - never handed to
        // Xlib's default handler, which prints and calls exit(1).
        return lwf::x11trap::X11ErrorTrap::Delegate(&ProbeErrorHandler, display, event);
    }
    if (event->error_code == BadWindow) {
        g_probe_errors.bad_window = true;
    } else {
        g_probe_errors.other = true;
    }
    return 0;
}

// Reads the first 32-bit item of a window property (AnyPropertyType so both
// WINDOW-typed _NET_ACTIVE_WINDOW and CARDINAL-typed _NET_WM_PID work).
bool ReadFirstPropertyItem32(Display* display, Window window, Atom atom, long* value) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long item_count = 0;
    unsigned long bytes_after = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(display, window, atom, 0, 1, False, AnyPropertyType,
                           &actual_type, &actual_format, &item_count, &bytes_after,
                           &data) != Success) {
        return false;
    }
    bool ok = data != nullptr && actual_format == 32 && item_count >= 1;
    if (ok) {
        *value = *reinterpret_cast<const long*>(data);
    }
    if (data != nullptr) {
        XFree(data);
    }
    return ok;
}

// The window that would receive keyboard input: the WM's _NET_ACTIVE_WINDOW,
// or the server's own focus tracking when the WM does not maintain it. None
// when neither is available. Runs under the caller's error trap.
Window FocusedWindowOf(Display* display) {
    Window focused = None;
    long value = 0;
    const Atom net_active_window = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
    if (net_active_window != None &&
        ReadFirstPropertyItem32(display, DefaultRootWindow(display), net_active_window,
                                &value) &&
        value != 0) {
        focused = static_cast<Window>(value);
    }
    if (focused == None) {
        // Fallback for window managers that do not maintain
        // _NET_ACTIVE_WINDOW: the X server's own focus tracking.
        int revert_to = 0;
        Window focus_window = None;
        if (XGetInputFocus(display, &focus_window, &revert_to) != 0 &&
            focus_window != None && focus_window != PointerRoot) {
            focused = focus_window;
        }
    }
    return focused;
}

// Real uid of the process owning <pid>, or -1 when /proc is unreadable or
// the status file has no uid line (kernel threads, races).
long OwnerUidOfPid(long pid) {
    std::ifstream status("/proc/" + std::to_string(pid) + "/status");
    if (!status.good()) {
        return -1;
    }
    const std::string text((std::istreambuf_iterator<char>(status)),
                           std::istreambuf_iterator<char>());
    return ParseRealUidFromProcStatus(text);
}

}  // namespace

FocusedWindowOwner ResolveFocusedWindowOwner() {
    // P1-3 (audit H5, FR-09): identify the window that would receive our
    // injected text and compare its owner's uid with ours. Best effort by
    // design: every unresolvable step below yields Unknown and the caller
    // proceeds (documented FR-09 limit). Native Wayland windows are
    // invisible to this X11 path (an XWayland root reports only X11
    // clients, or XOpenDisplay fails outright on Wayland-only sessions).
    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr) {
        return FocusedWindowOwner::Unknown;
    }

    // W04-1: trap errors for the whole probe. Every XID below names a
    // window this process does not own and cannot keep alive:
    // _NET_ACTIVE_WINDOW can hold a dead window (the WM updates it
    // asynchronously; an app that gained focus and died moments before the
    // dictation ended leaves a stale XID in the property), and the
    // XGetInputFocus fallback can report a window destroyed after its
    // reply. A BadWindow then reaches the error handler asynchronously,
    // and Xlib's default handler would exit(1) the daemon. A recorded
    // error means "ownership unresolvable" - the documented best-effort
    // outcome below (Unknown) - never a process exit. XSync flushes the
    // trap before the layer closes, mirroring the listener's grab-scoped
    // pattern (LinuxHotkeyListener.cpp).
    //
    // FD2 (RV-FD N1/N2/N3): the trap is a layer of the shared X11ErrorTrap.
    // The RAII scope installs and restores it under the process-wide trap
    // mutex, so a listener re-grab layer racing this probe can neither
    // overthrow this trap by restoring into it (N2's exit(1) resurrection)
    // nor leak this handler over an open listener layer; the restore also
    // runs on exception unwind, closing the old bad_alloc gap between
    // install and restore. The block ends before XCloseDisplay: the XSync
    // has drained every reply this probe can have caused, so no error can
    // be dispatched after the layer closes (XCloseDisplay sends no
    // requests of its own).
    g_probe_errors = ProbeErrorState{};
    Window focused = None;
    long value = 0;
    long pid = 0;
    bool guard_recorded_error = false;
    {
        const lwf::x11trap::X11ErrorTrap probe_trap(&ProbeErrorHandler, display);

        focused = FocusedWindowOf(display);

        if (focused != None) {
            const Atom net_wm_pid = XInternAtom(display, "_NET_WM_PID", False);
            if (net_wm_pid != None &&
                ReadFirstPropertyItem32(display, focused, net_wm_pid, &value)) {
                pid = value;
            }
        }
        XSync(display, False);
        // N1: an error no open trap owns was delegated past the whole chain
        // - recorded here (the probe is the outermost layer in its real
        // single-trap wiring) instead of the default handler's exit(1).
        // Read before the layer closes.
        guard_recorded_error = probe_trap.ForeignErrorRecorded();
    }
    XCloseDisplay(display);

    if (g_probe_errors.bad_window || g_probe_errors.other || guard_recorded_error) {
        // W04-1: the focused window died mid-probe (or the probe hit another
        // recoverable error): ownership is unresolvable, and Unknown is
        // exactly the best-effort answer the callers expect - injection
        // proceeds, the daemon lives on. FD2/N1: a guard-recorded foreign
        // error is folded into the same conservative outcome - the probe
        // cannot know whether its own connection was implicated, and
        // Unknown never blocks injection (the documented FR-09 fallback).
        return FocusedWindowOwner::Unknown;
    }

    if (pid <= 0) {
        return FocusedWindowOwner::Unknown;  // no _NET_WM_PID: best effort
    }
    const long owner = OwnerUidOfPid(pid);
    if (owner < 0) {
        return FocusedWindowOwner::Unknown;
    }
    return owner == static_cast<long>(getuid()) ? FocusedWindowOwner::SameUser
                                                : FocusedWindowOwner::OtherUser;
}

#else  // !LWF_HAVE_X11

FocusedWindowOwner ResolveFocusedWindowOwner() {
    // Built without X11 (or running where no X server exists): FR-09 focus
    // safety is best effort; Unknown lets the injector proceed.
    return FocusedWindowOwner::Unknown;
}

#endif  // LWF_HAVE_X11

#ifdef LWF_HAVE_X11

// Issue #87: WM_CLASS of the focused window for the app-profile resolver.
// Best effort like the owner probe above: no display (headless), a Wayland
// session (XWayland would only ever name X11 clients, so profiles would apply
// to some windows and silently not to others - the daemon reports the session
// instead), no focused window, a window without WM_CLASS or a window
// destroyed mid-read all yield the empty info, which the resolver maps to its
// default profile.
ActiveWindowInfo ReadActiveWindowX11() {
    ActiveWindowInfo info;
    if (std::getenv("WAYLAND_DISPLAY") != nullptr) {
        return info;
    }
    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr) {
        return info;
    }
    g_probe_errors = ProbeErrorState{};
    bool guard_recorded_error = false;
    {
        const lwf::x11trap::X11ErrorTrap probe_trap(&ProbeErrorHandler, display);
        const Window focused = FocusedWindowOf(display);
        if (focused != None) {
            lwf::x11::WindowClassHint hint;
            const bool found = lwf::x11::WalkWindowChain(display, focused, [&](Window window) {
                lwf::x11::WindowClassHint candidate;
                if (!lwf::x11::ReadWindowClassHint(display, window, candidate) ||
                    candidate.empty()) {
                    return false;
                }
                hint = std::move(candidate);
                return true;
            });
            if (found) {
                info.process_name = FormatWindowClass(hint.instance, hint.window_class);
            }
        }
        XSync(display, False);
        guard_recorded_error = probe_trap.ForeignErrorRecorded();
    }
    XCloseDisplay(display);
    // Only the read's own errors make the window unknown; an error from
    // another connection leaves the class that was read in place
    // (FinishWindowClassRead).
    return FinishWindowClassRead(std::move(info),
                                 g_probe_errors.bad_window || g_probe_errors.other,
                                 guard_recorded_error);
}

#endif  // LWF_HAVE_X11

ActiveWindowInfo FinishWindowClassRead(ActiveWindowInfo info, bool own_error,
                                       bool foreign_error) {
    if (own_error) {
        return ActiveWindowInfo{};
    }
    if (foreign_error) {
        lwf::Log::Warning("active window: an X error from another connection arrived during the "
                          "window class read; keeping the class that was read");
    }
    return info;
}

std::string FormatWindowClass(const std::string& instance, const std::string& window_class) {
    if (instance.empty()) {
        return window_class;
    }
    if (window_class.empty()) {
        return instance;
    }
    return instance + " " + window_class;
}

// Issue #87: on X11 the WM_CLASS instance and class of the focused window;
// the title stays empty (Linux profile rules match the window class, never a
// title). Built without X11 the window is unknown and every dictation
// resolves to the default profile.
class PosixActiveWindow : public IActiveWindow {
public:
    ActiveWindowInfo Get() override {
#ifdef LWF_HAVE_X11
        return ReadActiveWindowX11();
#else
        return {};
#endif
    }
};

IActiveWindow* CreateActiveWindow() {
    static PosixActiveWindow instance;
    return &instance;
}

#endif
