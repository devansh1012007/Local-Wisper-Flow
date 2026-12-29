#pragma once

// X11-only helpers shared by the two readers that walk from the focused
// window toward its top-level parent: the injector's terminal-class probe
// (os/LinuxTextInjector.cpp) and the active window's WM_CLASS read
// (os/ActiveWindow.cpp, issue #87). Include only under LWF_HAVE_X11.

#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <string>

namespace lwf::x11 {

// WM_CLASS of one window: the instance (res_name) and the class (res_class).
struct WindowClassHint {
    std::string instance;
    std::string window_class;

    bool empty() const { return instance.empty() && window_class.empty(); }
};

// Reads WM_CLASS from <window>; false when the window has no WM_CLASS or the
// read failed. A field the client did not set stays empty.
inline bool ReadWindowClassHint(Display* display, Window window, WindowClassHint& out) {
    XClassHint hint{};
    if (XGetClassHint(display, window, &hint) == 0) {
        return false;
    }
    if (hint.res_name != nullptr) {
        out.instance = hint.res_name;
    }
    if (hint.res_class != nullptr) {
        out.window_class = hint.res_class;
    }
    if (hint.res_name != nullptr) {
        XFree(hint.res_name);
    }
    if (hint.res_class != nullptr) {
        XFree(hint.res_class);
    }
    return true;
}

// A client's window tree is a few levels deep; the bound only guards against
// a malformed cycle.
constexpr int kMaxWindowChainDepth = 12;

// Calls visit(window) on <focused> and then on each ancestor up to (but
// excluding) the root, for at most kMaxWindowChainDepth levels; returns true
// at the first visit that returns true. The caller owns error trapping: a
// window destroyed mid-walk raises BadWindow asynchronously.
template <class Visitor>
bool WalkWindowChain(Display* display, Window focused, Visitor visit) {
    const Window root = DefaultRootWindow(display);
    Window current = focused;
    for (int depth = 0; depth < kMaxWindowChainDepth && current != None && current != root;
         ++depth) {
        if (visit(current)) {
            return true;
        }
        Window query_root = None;
        Window parent = None;
        Window* children = nullptr;
        unsigned int child_count = 0;
        if (!XQueryTree(display, current, &query_root, &parent, &children, &child_count)) {
            if (children != nullptr) {
                XFree(children);
            }
            return false;
        }
        if (children != nullptr) {
            XFree(children);
        }
        if (parent == None || parent == current || parent == root) {
            return false;
        }
        current = parent;
    }
    return false;
}

}  // namespace lwf::x11
