#pragma once

// Issue #63 ("Linux: clipboard can be restored before a slow app has pasted"):
// the in-process owner of the X11 CLIPBOARD selection. The injector places a
// dictation by taking the selection on a private connection and answering the
// paste itself (LinuxSelectionOwner, os/LinuxTextInjector.h), which lets it
// see the SelectionRequest of the pasting application instead of guessing
// the restore moment with a timer.
//
// App build only, and only when X11 was found (CMakeLists.txt appends this
// next to LinuxHotkeyListener.cpp); never compiled into lwf_tests - every
// decision lives in os/X11SelectionPolicy.h, which is Xlib-free.
//
// Thread model: Own() runs on the engine thread before the event thread
// starts; afterwards the connection is touched only by the event thread
// until Release() has joined it. The injector guarantees at most one live
// owner at a time, so the process-wide error trap below has one layer.

#include "os/LinuxTextInjector.h"

#include <memory>

class X11SelectionOwner final : public LinuxSelectionOwner {
public:
    X11SelectionOwner();
    ~X11SelectionOwner() override;

    X11SelectionOwner(const X11SelectionOwner&) = delete;
    X11SelectionOwner& operator=(const X11SelectionOwner&) = delete;

    bool Own(const std::string& text) override;
    void Release() override;
    RequestStats RequestsServed() const override;
    bool OwnershipHeld() const override;
    bool LostToAnotherClient() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
