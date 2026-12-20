#pragma once

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/IHotkeyListener.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class WindowsHotkeyListener : public IHotkeyListener {
public:
    WindowsHotkeyListener(std::vector<Binding> bindings, HotkeyTracker::Options options);
    ~WindowsHotkeyListener() override;

    WindowsHotkeyListener(const WindowsHotkeyListener&) = delete;
    WindowsHotkeyListener& operator=(const WindowsHotkeyListener&) = delete;

    void Start() override;
    void Stop() override;
    bool PollEvent(EngineEvent& out) override;
    void SetCancelArmed(bool armed) override;

    void UpdateBindings(std::vector<Binding> bindings) override;
    void SetTrackerOptions(const HotkeyTracker::Options& options);
    void BeginLearnMode();
    bool TryTakeLearnedBinding(std::string& out);
    bool HookInstalled() const;

    // Defined in WindowsHotkeyListener.cpp (pImpl). Must be public: the .cpp
    // defines Impl at namespace scope, which C++ only allows for public
    // nested types (caught by the G3 zig type-check, 2026-12-19).
    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};
