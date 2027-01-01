#pragma once

#include "core/ErrorCode.h"
#include "core/RateLimiter.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

class UiBus;
class SettingsStore;

class WindowsTray {
public:
    WindowsTray(UiBus& bus, SettingsStore& settings);
    ~WindowsTray();

    WindowsTray(const WindowsTray&) = delete;
    WindowsTray& operator=(const WindowsTray&) = delete;

    void Start();
    void Stop();
    void NotifyError(ErrorCode code, const std::string& detail);
    void NotifyInfo(const std::string& title, const std::string& body);

    // GUI-12: live tray tooltip status + Sleep/Wake menu item integration.
    void SetTooltipStatus(const std::string& status_label);
    void SetSleepStateProvider(std::function<int()> state_provider);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

namespace Autostart {

bool IsEnabled();
bool SetEnabled(bool enabled);

}
