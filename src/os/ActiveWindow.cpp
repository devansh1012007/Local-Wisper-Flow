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

std::string ToLower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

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
    XCloseDisplay(display);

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
