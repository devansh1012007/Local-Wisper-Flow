#pragma once

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"

#include <string>
#include <vector>

class IHotkeyListener {
public:
    virtual ~IHotkeyListener() = default;

    virtual void Start() = 0;
    virtual void Stop() = 0;
    virtual bool PollEvent(EngineEvent& out) = 0;
    virtual void SetCancelArmed(bool armed) = 0;

    // P1-8 (FR-16, UP-N10): swap the active bindings on a live listener.
    // The Linux SIGHUP reload and the Windows ApplySettings path both call
    // this (the X11 backend re-grabs on its next loop pass, evdev swaps
    // its tracker bindings under its own lock). Default no-op so headless
    // and test implementations stay valid.
    virtual void UpdateBindings(std::vector<Binding> bindings) { (void)bindings; }

    // Optional keyboard learning surface. Backends without an interactive
    // global-keyboard capture path (for example evdev-only and headless
    // listeners) return false; Linux X11 supports it.
    virtual bool BeginLearnMode() { return false; }
    virtual bool TryTakeLearnedBinding(std::string& out) {
        (void)out;
        return false;
    }
};
