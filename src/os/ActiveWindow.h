#pragma once

#include "core/IActiveWindow.h"

#include <string>

// Focused-window ownership (P1-3, audit H5, FR-09): the best-effort answer
// to "who owns the window that would receive our injected text?".
enum class FocusedWindowOwner {
    Unknown,    // headless, built without X11, or the window has no _NET_WM_PID
    SameUser,   // focused window is owned by our uid: safe to inject
    OtherUser,  // focused window is owned by a different uid (e.g. a root-owned app);
                // does not identify sudo prompts inside same-user terminals
};

// Resolves the ownership of the currently focused window: _NET_ACTIVE_WINDOW
// on the root window (XGetInputFocus fallback) -> _NET_WM_PID -> the real uid
// from /proc/<pid>/status, compared with getuid(). Best effort per FR-09:
// anything unresolvable (headless, built without X11, native Wayland windows,
// a window without _NET_WM_PID) is Unknown and callers proceed.
FocusedWindowOwner ResolveFocusedWindowOwner();

// Parses the real uid (first field of the Uid line) out of a
// /proc/<pid>/status dump; -1 when no readable Uid line is present. Pure
// helper, exposed for unit tests.
long ParseRealUidFromProcStatus(const std::string& proc_status);

// Issue #87: the two helpers below are defined in the POSIX translation
// unit only (os/ActiveWindow.cpp compiles them outside its _WIN32 branch),
// so they are declared here only where they exist: a Windows caller would
// otherwise be a link error instead of a compile error.
#ifndef _WIN32

// Issue #87: the resolver's process name for an X11 window - its WM_CLASS
// instance and class, space-separated ("gnome-terminal-server
// Gnome-terminal"), so a profile rule's process regex matches either field.
// Either field may be empty; with both empty the result is empty.
std::string FormatWindowClass(const std::string& instance, const std::string& window_class);

// Issue #87: the result of a WM_CLASS read (os/ActiveWindow.cpp) given what
// went wrong while it ran. own_error: the read's own X connection raised an
// error (the window died mid-read), so the window is unknown. Otherwise
// <info> stands. foreign_error: an error from ANOTHER connection (the
// listener's grab burst, the selection owner's event thread) was delegated
// past the whole trap stack while this read's trap was installed and
// recorded by the guard (os/X11ErrorTrap.h, FD2/N1). It says nothing about
// the window whose class was read, so the class is kept and one fixed,
// bounded warning line is logged - the guard records only the fact of the
// error, never its text, and the class itself is never logged. A read whose
// own connection failed logs nothing extra: its unknown result is the
// documented best effort. Xlib-free, exposed for unit tests.
ActiveWindowInfo FinishWindowClassRead(ActiveWindowInfo info, bool own_error,
                                       bool foreign_error);

#endif  // !_WIN32

IActiveWindow* CreateActiveWindow();
