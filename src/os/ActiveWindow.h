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

// Issue #87: the resolver's process name for an X11 window - its WM_CLASS
// instance and class, space-separated ("gnome-terminal-server
// Gnome-terminal"), so a profile rule's process regex matches either field.
// Either field may be empty; with both empty the result is empty.
std::string FormatWindowClass(const std::string& instance, const std::string& window_class);

IActiveWindow* CreateActiveWindow();
