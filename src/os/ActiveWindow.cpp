#include "core/IActiveWindow.h"
#include "os/ActiveWindow.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#ifdef LWF_HAVE_X11
#include <X11/Xlib.h>
#endif
#include <unistd.h>

#include <fstream>
#include <sstream>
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

class PosixActiveWindow : public IActiveWindow {
public:
    ActiveWindowInfo Get() override { return {}; }
};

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
// and continue for the probe's own connection, delegate everything else to
// the handler installed before us so overlapping traps keep their own
// errors (the W04-3 chained handler does the same in the other direction).
// The engine thread is this probe's only caller, so the state below has a
// single writer at a time.
struct ProbeErrorState {
    bool bad_window = false;  // the focused XID died mid-probe
    bool other = false;       // anything else the probe triggered
};
ProbeErrorState g_probe_errors;
Display* g_probe_display = nullptr;
int (*g_probe_previous_handler)(Display*, XErrorEvent*) = nullptr;

int ProbeErrorHandler(Display* display, XErrorEvent* event) {
    if (display != g_probe_display) {
        // Not ours: an error from another connection (the listener's grab
        // burst on its worker thread, the injector's typing display)
        // arrived while this trap was the globally installed handler.
        // Hand it to the previous handler so its owner still sees it; a
        // null previous means the Xlib default was installed, and
        // swallowing matches what a trap is for (never exit the daemon for
        // another connection's transient error).
        return g_probe_previous_handler != nullptr
                   ? g_probe_previous_handler(display, event)
                   : 0;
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
    // trap before the previous handler is restored, mirroring the
    // listener's grab-scoped pattern (LinuxHotkeyListener.cpp).
    g_probe_errors = ProbeErrorState{};
    g_probe_display = display;
    g_probe_previous_handler = XSetErrorHandler(&ProbeErrorHandler);

    Window focused = None;
    const Atom net_active_window = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
    long value = 0;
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

    long pid = 0;
    if (focused != None) {
        const Atom net_wm_pid = XInternAtom(display, "_NET_WM_PID", False);
        if (net_wm_pid != None &&
            ReadFirstPropertyItem32(display, focused, net_wm_pid, &value)) {
            pid = value;
        }
    }
    XSync(display, False);
    XSetErrorHandler(g_probe_previous_handler);
    XCloseDisplay(display);

    if (g_probe_errors.bad_window || g_probe_errors.other) {
        // W04-1: the focused window died mid-probe (or the probe hit another
        // recoverable error): ownership is unresolvable, and Unknown is
        // exactly the best-effort answer the callers expect - injection
        // proceeds, the daemon lives on.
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

IActiveWindow* CreateActiveWindow() {
    static PosixActiveWindow instance;
    return &instance;
}

#endif
