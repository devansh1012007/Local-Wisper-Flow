#pragma once

// Native OS file dialog helpers for the Windows GUI frontend (GUI-04, GUI-06,
// STU-03, STU-08, STU-11). Non-Windows builds compile cleanly as no-op stubs.

#include <optional>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <cwchar>
#endif

namespace lwf::ui::FileDialogs {

#ifdef _WIN32
namespace detail {

inline std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
                                        static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()),
                        &wide[0], len);
    return wide;
}

inline std::string WideToUtf8(const wchar_t* wide) {
    if (wide == nullptr || wide[0] == L'\0') {
        return {};
    }
    const int len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, &utf8[0], len, nullptr, nullptr);
    return utf8;
}

}  // namespace detail
#endif

// Opens a native file picker for local speech/LLM model files (*.bin, *.gguf).
inline std::optional<std::string> PickModelFile(const std::string& initial_dir = {}) {
#ifdef _WIN32
    wchar_t file_buf[4096] = {};
    const std::wstring init_dir_w = detail::Utf8ToWide(initial_dir);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"Model files (*.bin;*.gguf)\0*.bin;*.gguf\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(file_buf) / sizeof(file_buf[0]));
    ofn.lpstrInitialDir = init_dir_w.empty() ? nullptr : init_dir_w.c_str();
    ofn.lpstrTitle = L"Select Speech Model File";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        std::string chosen = detail::WideToUtf8(file_buf);
        if (!chosen.empty()) {
            return chosen;
        }
    }
#else
    (void)initial_dir;
#endif
    return std::nullopt;
}

// Generic open-file picker with double-NUL-terminated Win32 wide filter string.
inline std::optional<std::string> PickOpenFile(const wchar_t* title,
                                               const wchar_t* filter,
                                               const std::string& initial_dir = {}) {
#ifdef _WIN32
    wchar_t file_buf[4096] = {};
    const std::wstring init_dir_w = detail::Utf8ToWide(initial_dir);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(file_buf) / sizeof(file_buf[0]));
    ofn.lpstrInitialDir = init_dir_w.empty() ? nullptr : init_dir_w.c_str();
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        std::string chosen = detail::WideToUtf8(file_buf);
        if (!chosen.empty()) {
            return chosen;
        }
    }
#else
    (void)title;
    (void)filter;
    (void)initial_dir;
#endif
    return std::nullopt;
}

// Generic save-file picker with double-NUL-terminated Win32 wide filter string.
inline std::optional<std::string> PickSaveFile(const wchar_t* title,
                                               const wchar_t* filter,
                                               const wchar_t* default_ext,
                                               const std::string& default_name = {},
                                               const std::string& initial_dir = {}) {
#ifdef _WIN32
    wchar_t file_buf[4096] = {};
    const std::wstring def_name_w = detail::Utf8ToWide(default_name);
    if (!def_name_w.empty()) {
        wcsncpy_s(file_buf, def_name_w.c_str(), _TRUNCATE);
    }
    const std::wstring init_dir_w = detail::Utf8ToWide(initial_dir);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(file_buf) / sizeof(file_buf[0]));
    ofn.lpstrInitialDir = init_dir_w.empty() ? nullptr : init_dir_w.c_str();
    ofn.lpstrTitle = title;
    ofn.lpstrDefExt = default_ext;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) {
        std::string chosen = detail::WideToUtf8(file_buf);
        if (!chosen.empty()) {
            return chosen;
        }
    }
#else
    (void)title;
    (void)filter;
    (void)default_ext;
    (void)default_name;
    (void)initial_dir;
#endif
    return std::nullopt;
}

// Opens a folder or file path in Windows Explorer / default OS handler.
inline void OpenPathInOS(const std::string& path) {
#ifdef _WIN32
    if (!path.empty()) {
        const std::wstring wide = detail::Utf8ToWide(path);
        if (!wide.empty()) {
            ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
#else
    (void)path;
#endif
}

}  // namespace lwf::ui::FileDialogs
