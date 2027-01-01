#pragma once

// Windows system light/dark theme detection (GUI-14), confined to src/os/
// per hygiene gate G4.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace lwf::os {

inline bool IsSystemLightTheme() {
#ifdef _WIN32
    DWORD value = 0;
    DWORD size = sizeof(value);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &size);
    if (status == ERROR_SUCCESS) {
        return value != 0;
    }
#endif
    return false;
}

}  // namespace lwf::os
