#include "os/WindowsTextInjector.h"

#include "core/ErrorCode.h"
#include "core/InjectionException.h"
#include "core/Log.h"

#include <windows.h>

#include <optional>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kClipboardOpenRetries = 8;

// SavedClipboardFormat now lives in WindowsTextInjector.h (W05-04: the
// selection capture keeps a multi-format snapshot, so the struct crossed
// into the class member); UINT widens/narrows to its std::uint32_t member
// on every supported toolchain.

bool IsDelayedRenderOrHandleFormat(UINT format) {
    // DSP (delayed-render) formats per winuser.h: TEXT/BITMAP/METAFILEPICT/
    // ENHMETAFILE. There is no CF_DSPPALETTE (the previous list guessed one,
    // which no toolchain's headers define - caught by the G3 zig type-check,
    // 2026-12-19).
    if (format == CF_BITMAP || format == CF_PALETTE || format == CF_METAFILEPICT ||
        format == CF_ENHMETAFILE || format == CF_DSPBITMAP ||
        format == CF_DSPMETAFILEPICT || format == CF_DSPENHMETAFILE) {
        return true;
    }
    return format >= 0x0300 && format <= 0x0308;
}

std::vector<SavedClipboardFormat> CaptureClipboardFormats() {
    std::vector<SavedClipboardFormat> saved;
    UINT format = 0;
    for (;;) {
        format = EnumClipboardFormats(format);
        if (format == 0) {
            break;
        }
        if (IsDelayedRenderOrHandleFormat(format)) {
            continue;
        }
        HANDLE handle = GetClipboardData(format);
        if (handle == nullptr) {
            continue;
        }
        SIZE_T size = GlobalSize(handle);
        if (size == 0) {
            continue;
        }
        const void* data = GlobalLock(handle);
        if (data == nullptr) {
            continue;
        }
        SavedClipboardFormat entry;
        entry.format = format;
        entry.data.assign(static_cast<const BYTE*>(data),
                          static_cast<const BYTE*>(data) + size);
        GlobalUnlock(handle);
        saved.push_back(std::move(entry));
    }
    return saved;
}

// W05-04: true when the (open) clipboard holds a format that cannot be
// byte-copied with GlobalLock (GDI handles, delayed-render formats). The
// content of such a format would be destroyed by the Ctrl+C overwrite in
// WindowsSelectionCapture::CaptureSelection, so the capture must refuse to
// run instead of losing the user's clipboard.
bool HasUncopyableClipboardFormat() {
    UINT format = 0;
    for (;;) {
        format = EnumClipboardFormats(format);
        if (format == 0) {
            break;
        }
        if (IsDelayedRenderOrHandleFormat(format)) {
            return true;
        }
    }
    return false;
}

void RestoreClipboardFormats(const std::vector<SavedClipboardFormat>& saved) {
    if (saved.empty()) {
        return;
    }
    if (!OpenClipboard(nullptr)) {
        lwf::Log::Warning("clipboard restore failed: could not reopen clipboard");
        return;
    }
    EmptyClipboard();
    std::size_t restored = 0;
    for (const SavedClipboardFormat& entry : saved) {
        HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, entry.data.size());
        if (handle == nullptr) {
            continue;
        }
        void* target = GlobalLock(handle);
        if (target == nullptr) {
            GlobalFree(handle);
            continue;
        }
        std::memcpy(target, entry.data.data(), entry.data.size());
        GlobalUnlock(handle);
        if (SetClipboardData(entry.format, handle) != nullptr) {
            ++restored;
        } else {
            GlobalFree(handle);
        }
    }
    CloseClipboard();
    if (restored != saved.size()) {
        lwf::Log::Warning("clipboard restore incomplete: " + std::to_string(restored) + "/" +
                     std::to_string(saved.size()));
    }
}

void SetClipboardExclusionFormats() {
    const UINT exclude_monitor = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    const UINT include_history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    const UINT upload_cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    const DWORD zero_value = 0;
    if (exclude_monitor != 0) {
        HANDLE handle = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
        if (handle != nullptr) {
            void* target = GlobalLock(handle);
            if (target != nullptr) {
                *static_cast<DWORD*>(target) = zero_value;
                GlobalUnlock(handle);
                if (SetClipboardData(exclude_monitor, handle) == nullptr) {
                    GlobalFree(handle);
                }
            } else {
                GlobalFree(handle);
            }
        }
    }
    for (const UINT format : {include_history, upload_cloud}) {
        if (format == 0) {
            continue;
        }
        HANDLE handle = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
        if (handle != nullptr) {
            void* target = GlobalLock(handle);
            if (target != nullptr) {
                *static_cast<DWORD*>(target) = zero_value;
                GlobalUnlock(handle);
                if (SetClipboardData(format, handle) == nullptr) {
                    GlobalFree(handle);
                }
            } else {
                GlobalFree(handle);
            }
        }
    }
}

std::string Lower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// W05-06: the paste-chord vocabulary of app_profiles.json, parsed
// token-by-token (previously substring finds silently dropped unknown
// modifiers, so a profile chord like "alt+v" sent a bare 'V' keypress -
// i.e. it typed "v" into the target app instead of pasting).
struct ParsedChord {
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool insert_key = false;
    bool unknown_token = false;
};

ParsedChord ParsePasteChord(const std::string& chord) {
    ParsedChord parsed;
    std::size_t pos = 0;
    for (;;) {
        const std::size_t plus = chord.find('+', pos);
        const std::string token = chord.substr(
            pos, plus == std::string::npos ? std::string::npos : plus - pos);
        if (token == "ctrl") {
            parsed.ctrl = true;
        } else if (token == "shift") {
            parsed.shift = true;
        } else if (token == "alt") {
            parsed.alt = true;
        } else if (token == "insert") {
            parsed.insert_key = true;
        } else if (token == "v") {
            // Recognized filler (RV-FF N5: the field was write-only - the
            // v_key selection at the call site uses insert_key only).
        } else {
            parsed.unknown_token = true;
        }
        if (plus == std::string::npos) {
            break;
        }
        pos = plus + 1;
    }
    return parsed;
}

}

void WindowsTextInjector::SetPasteChordProvider(std::function<std::string()> provider) {
    paste_chord_provider_ = std::move(provider);
}

void WindowsTextInjector::SetInjectDelayMs(int delay_ms) {
    inject_delay_ms_ = delay_ms;
}

bool WindowsTextInjector::ForegroundIsElevated() const {
    HWND foreground = GetForegroundWindow();
    if (foreground == nullptr) {
        return false;
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(foreground, &process_id);
    if (process_id == 0) {
        return false;
    }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (process == nullptr) {
        return false;
    }
    HANDLE token = nullptr;
    const bool opened = OpenProcessToken(process, TOKEN_QUERY, &token) != 0;
    bool elevated = false;
    if (opened && token != nullptr) {
        DWORD return_length = 0;
        GetTokenInformation(token, TokenElevation, &elevated, sizeof(elevated), &return_length);
        CloseHandle(token);
    }
    CloseHandle(process);

    bool we_are_elevated = false;
    HANDLE our_token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &our_token) && our_token != nullptr) {
        DWORD return_length = 0;
        GetTokenInformation(our_token, TokenElevation, &we_are_elevated,
                            sizeof(we_are_elevated), &return_length);
        CloseHandle(our_token);
    }
    return elevated && !we_are_elevated;
}

bool WindowsTextInjector::InjectViaTyping(const std::string& text) {
    if (text.size() > 4000) {
        return false;
    }
    if (inject_delay_ms_ > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(inject_delay_ms_));
    }
    const int wide_length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                                static_cast<int>(text.size()), nullptr, 0);
    if (wide_length <= 0) {
        return false;
    }
    std::wstring wide(static_cast<std::size_t>(wide_length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &wide[0],
                        wide_length);

    std::vector<INPUT> inputs;
    inputs.reserve(wide.size() * 2);
    for (const wchar_t c : wide) {
        INPUT down{};
        down.type = INPUT_KEYBOARD;
        down.ki.wScan = static_cast<WORD>(c);
        down.ki.dwFlags = KEYEVENTF_UNICODE;
        inputs.push_back(down);
        INPUT up = down;
        up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        inputs.push_back(up);
    }
    if (inputs.empty()) {
        return true;
    }
    const UINT sent = SendInput(static_cast<UINT>(inputs.size()), inputs.data(),
                                static_cast<int>(sizeof(INPUT)));
    return sent == inputs.size();
}

void WindowsTextInjector::PasteChord(const std::string& paste_chord) {
    const std::string chord = Lower(paste_chord.empty() ? std::string("ctrl+v") : paste_chord);
    ParsedChord parsed = ParsePasteChord(chord);
    if (parsed.unknown_token) {
        // W05-06: an unrecognized chord ("win+v", a typo, an empty token)
        // must never fall through to a partial/bare keypress - say so and
        // use the documented default instead.
        lwf::Log::Warning("unknown paste chord \"" + paste_chord +
                         "\" - falling back to ctrl+v");
        parsed = ParsePasteChord("ctrl+v");
    }

    std::vector<INPUT> inputs;
    const WORD v_key = parsed.insert_key ? VK_INSERT : static_cast<WORD>('V');
    INPUT modifier{};
    modifier.type = INPUT_KEYBOARD;
    modifier.ki.wVk = VK_CONTROL;
    if (parsed.ctrl) {
        inputs.push_back(modifier);
    }
    modifier.ki.wVk = VK_SHIFT;
    if (parsed.shift) {
        inputs.push_back(modifier);
    }
    // W05-06: alt is now part of the vocabulary (e.g. "alt+v" chords in
    // terminal profiles that do not use ctrl+v).
    modifier.ki.wVk = VK_MENU;
    if (parsed.alt) {
        inputs.push_back(modifier);
    }
    INPUT key{};
    key.type = INPUT_KEYBOARD;
    key.ki.wVk = v_key;
    inputs.push_back(key);
    INPUT key_up = key;
    key_up.ki.dwFlags = KEYEVENTF_KEYUP;
    inputs.push_back(key_up);
    INPUT modifier_up{};
    modifier_up.type = INPUT_KEYBOARD;
    modifier_up.ki.dwFlags = KEYEVENTF_KEYUP;
    if (parsed.alt) {
        modifier_up.ki.wVk = VK_MENU;
        inputs.push_back(modifier_up);
    }
    if (parsed.shift) {
        modifier_up.ki.wVk = VK_SHIFT;
        inputs.push_back(modifier_up);
    }
    if (parsed.ctrl) {
        modifier_up.ki.wVk = VK_CONTROL;
        inputs.push_back(modifier_up);
    }
    SendInput(static_cast<UINT>(inputs.size()), inputs.data(),
              static_cast<int>(sizeof(INPUT)));
}

void WindowsTextInjector::InjectViaClipboard(const std::string& text,
                                             const std::string& paste_chord) {
    const UINT cf_unicode = CF_UNICODETEXT;
    const int wide_length =
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    if (wide_length <= 0) {
        throw InjectionException(ErrorCode::InjectFailed, "utf8 conversion failed");
    }

    bool opened = false;
    for (int attempt = 0; attempt < kClipboardOpenRetries && !opened; ++attempt) {
        opened = OpenClipboard(nullptr) != 0;
        if (!opened) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25 << attempt));
        }
    }
    if (!opened) {
        throw InjectionException(ErrorCode::ClipboardBusy,
                                      "clipboard could not be opened after retries");
    }

    std::vector<SavedClipboardFormat> saved = CaptureClipboardFormats();
    EmptyClipboard();

    // W05-01: CF_UNICODETEXT is a null-terminated UTF-16 string, so the
    // payload must include the trailing L'\0'. GMEM_MOVEABLE memory is not
    // zero-initialized, so the terminator is written explicitly (an extra
    // GlobalSize check would be tautological: GlobalAlloc returns exactly
    // the requested byte count or fails).
    HGLOBAL handle = GlobalAlloc(
        GMEM_MOVEABLE, (static_cast<SIZE_T>(wide_length) + 1) * sizeof(wchar_t));
    if (handle == nullptr) {
        CloseClipboard();
        RestoreClipboardFormats(saved);
        throw InjectionException(ErrorCode::InjectFailed, "clipboard alloc failed");
    }
    void* target = GlobalLock(handle);
    if (target == nullptr) {
        GlobalFree(handle);
        CloseClipboard();
        RestoreClipboardFormats(saved);
        throw InjectionException(ErrorCode::InjectFailed, "clipboard lock failed");
    }
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        static_cast<wchar_t*>(target), wide_length);
    static_cast<wchar_t*>(target)[wide_length] = L'\0';
    GlobalUnlock(handle);

    if (SetClipboardData(cf_unicode, handle) == nullptr) {
        GlobalFree(handle);
        CloseClipboard();
        RestoreClipboardFormats(saved);
        throw InjectionException(ErrorCode::InjectFailed, "clipboard set failed");
    }
    SetClipboardExclusionFormats();
    CloseClipboard();
    // W05-07: the sequence number taken after our SetClipboardData calls is
    // the ownership test for the delayed restore below - any later
    // modification (the user copying something) bumps it.
    const DWORD placed_sequence = GetClipboardSequenceNumber();

    if (inject_delay_ms_ > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(inject_delay_ms_));
    }
    PasteChord(paste_chord);

    std::thread([saved = std::move(saved), placed_sequence]() mutable {
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        // W05-07: restore only when the clipboard is still exactly what we
        // placed (same sequence number). The previous "any CF_UNICODETEXT is
        // ours" heuristic wiped a user copy made inside this 120 ms window;
        // a mismatch means the user owns the clipboard now - leave it alone.
        if (GetClipboardSequenceNumber() != placed_sequence) {
            return;
        }
        RestoreClipboardFormats(saved);
    }).detach();
}

void WindowsTextInjector::InjectText(const std::string& text) {
    if (text.empty()) {
        return;
    }
    if (ForegroundIsElevated()) {
        throw InjectionException(ErrorCode::InjectBlockedElevated,
                                      "target window is elevated; run the app as admin to paste there");
    }
    std::string paste_chord = "ctrl+v";
    if (paste_chord_provider_) {
        paste_chord = paste_chord_provider_();
    }
    try {
        InjectViaClipboard(text, paste_chord);
        return;
    } catch (const InjectionException& e) {
        if (e.Code() != ErrorCode::ClipboardBusy) {
            throw;
        }
        lwf::Log::Warning("clipboard busy, falling back to SendInput typing");
    }
    if (!InjectViaTyping(text)) {
        throw InjectionException(ErrorCode::InjectFailed,
                                      "SendInput typing fallback failed");
    }
}

std::optional<std::string> WindowsSelectionCapture::CaptureSelection() {
    if (!OpenClipboard(nullptr)) {
        return std::nullopt;
    }
    // W05-04: a handle/delayed-render format (CF_BITMAP, CF_ENHMETAFILE,
    // ...) cannot be byte-copied with GlobalLock, so its content would be
    // destroyed by the Ctrl+C overwrite below. Leave the clipboard
    // untouched and fail the capture instead of losing the user's data
    // (command mode surfaces its usual "select some text first" error and
    // the reason is logged).
    if (HasUncopyableClipboardFormat()) {
        CloseClipboard();
        lwf::Log::Warning(
            "selection capture skipped: the clipboard holds a format that "
            "cannot be saved and restored");
        return std::nullopt;
    }
    saved_clipboard_.clear();
    // W05-04: snapshot every restorable format (not just CF_UNICODETEXT) so
    // the restore can put the user's clipboard fully back (file lists,
    // custom formats, text with its original bytes).
    saved_formats_ = CaptureClipboardFormats();
    if (const HANDLE handle = GetClipboardData(CF_UNICODETEXT); handle != nullptr) {
        if (const void* data = GlobalLock(handle); data != nullptr) {
            const int size = WideCharToMultiByte(CP_UTF8, 0, static_cast<const wchar_t*>(data), -1,
                                                 nullptr, 0, nullptr, nullptr);
            if (size > 0) {
                std::string utf8(static_cast<std::size_t>(size), '\0');
                WideCharToMultiByte(CP_UTF8, 0, static_cast<const wchar_t*>(data), -1, &utf8[0],
                                    size, nullptr, nullptr);
                utf8.pop_back();
                saved_clipboard_ = std::move(utf8);
            }
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    clipboard_saved_ = true;

    std::vector<INPUT> chord;
    INPUT down{};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = VK_CONTROL;
    chord.push_back(down);
    INPUT key = down;
    key.ki.wVk = static_cast<WORD>('C');
    chord.push_back(key);
    INPUT key_up = key;
    key_up.ki.dwFlags = KEYEVENTF_KEYUP;
    chord.push_back(key_up);
    INPUT ctrl_up = down;
    ctrl_up.ki.dwFlags = KEYEVENTF_KEYUP;
    chord.push_back(ctrl_up);
    SendInput(static_cast<UINT>(chord.size()), chord.data(), sizeof(INPUT));

    const auto start = std::chrono::steady_clock::now();
    std::string selected;
    for (;;) {
        if (std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start)
                .count() > 300) {
            RestoreClipboard();
            clipboard_saved_ = false;
            return std::nullopt;
        }
        if (OpenClipboard(nullptr)) {
            if (const HANDLE handle = GetClipboardData(CF_UNICODETEXT); handle != nullptr) {
                if (const void* data = GlobalLock(handle); data != nullptr) {
                    const int size = WideCharToMultiByte(CP_UTF8, 0,
                                                         static_cast<const wchar_t*>(data), -1,
                                                         nullptr, 0, nullptr, nullptr);
                    if (size > 0) {
                        std::string utf8(static_cast<std::size_t>(size), '\0');
                        WideCharToMultiByte(CP_UTF8, 0, static_cast<const wchar_t*>(data), -1,
                                            &utf8[0], size, nullptr, nullptr);
                        utf8.pop_back();
                        selected = std::move(utf8);
                    }
                    GlobalUnlock(handle);
                }
            }
            CloseClipboard();
            if (!selected.empty() && selected != saved_clipboard_) {
                return selected;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void WindowsSelectionCapture::RestoreClipboard() {
    if (!clipboard_saved_) {
        return;
    }
    clipboard_saved_ = false;
    if (!saved_formats_.empty()) {
        // W05-04: restore the full multi-format snapshot (the raw captured
        // bytes include each format's original terminator, so no
        // re-encoding is involved). RestoreClipboardFormats logs open and
        // partial-restore failures.
        RestoreClipboardFormats(saved_formats_);
        saved_formats_.clear();
        return;
    }
    // The clipboard was empty at capture time (nothing copyable was on it):
    // clear whatever the Ctrl+C overwrite left behind so it returns to its
    // original state.
    if (!OpenClipboard(nullptr)) {
        lwf::Log::Warning("clipboard restore failed: could not reopen clipboard");
        return;
    }
    EmptyClipboard();
    CloseClipboard();
}
