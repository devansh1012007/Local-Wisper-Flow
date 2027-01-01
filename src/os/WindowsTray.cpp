#include "os/WindowsTray.h"

#include "core/Log.h"
#include "core/SettingsStore.h"
#include "core/UiBus.h"

#include <windows.h>
#include <shellapi.h>

#include <condition_variable>
#include <mutex>
#include <string>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

constexpr UINT kWmTrayIcon = WM_APP + 7;
constexpr UINT kWmOpenSettingsEvent = WM_APP + 8;
constexpr int kIconId = 1;
constexpr int kMenuEnable = 1001;
constexpr int kMenuSettings = 1002;
constexpr int kMenuHistory = 1003;
constexpr int kMenuLogs = 1004;
constexpr int kMenuAutostart = 1005;
constexpr int kMenuQuit = 1006;

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"LocalWisperFlow";

// W05-02: proper UTF-8 -> UTF-16 for the balloon text. The previous
// byte-per-char std::wstring(begin, end) widened any non-ASCII detail into
// mojibake.
std::wstring Utf8ToWide(const std::string& text) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                           static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        &wide[0], length);
    return wide;
}

}

struct WindowsTray::Impl {
    UiBus& bus;
    SettingsStore& settings;
    RateLimiter notify_limiter{10000};
    std::thread thread;
    std::atomic<bool> running{false};
    HWND window = nullptr;
    NOTIFYICONDATAW icon_data{};
    std::mutex mutex;

    explicit Impl(UiBus& bus_ref, SettingsStore& settings_ref) : bus(bus_ref), settings(settings_ref) {}

    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    void ShowContextMenu();
    void ReaddIcon();
};

LRESULT CALLBACK WindowsTray::Impl::WindowProc(HWND window, UINT message, WPARAM wParam,
                                               LPARAM lParam) {
    WindowsTray::Impl* self = reinterpret_cast<WindowsTray::Impl*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self == nullptr) {
        return DefWindowProcW(window, message, wParam, lParam);
    }
    if (message == kWmTrayIcon) {
        if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
            self->ShowContextMenu();
        } else if (LOWORD(lParam) == WM_LBUTTONUP) {
            self->bus.PostCommand(UiCommandType::OpenSettings);
        }
        return 0;
    }
    if (message == WM_COMMAND) {
        const int command = LOWORD(wParam);
        switch (command) {
            case kMenuEnable: {
                const bool now_enabled = self->settings.GetBool("dictation_enabled") == false;
                self->settings.SetBool("dictation_enabled", now_enabled);
                self->bus.PostCommand(UiCommandType::SetEnabled, now_enabled ? "1" : "0");
                break;
            }
            case kMenuSettings:
                self->bus.PostCommand(UiCommandType::OpenSettings);
                break;
            case kMenuHistory:
                self->bus.PostCommand(UiCommandType::OpenHistory);
                break;
            case kMenuLogs:
                self->bus.PostCommand(UiCommandType::OpenLogsFolder);
                break;
            case kMenuAutostart:
                Autostart::SetEnabled(!Autostart::IsEnabled());
                break;
            case kMenuQuit:
                self->bus.PostCommand(UiCommandType::Quit);
                break;
            default:
                break;
        }
        return 0;
    }
    if (message == kWmOpenSettingsEvent) {
        self->bus.PostCommand(UiCommandType::OpenSettings);
        return 0;
    }
    if (message == WM_DESTROY) {
        // W05-02: icon_data is shared with NotifyError on the engine worker
        // thread; hold the same mutex while handing the struct to the shell.
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            Shell_NotifyIconW(NIM_DELETE, &self->icon_data);
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void WindowsTray::Impl::ShowContextMenu() {
    POINT point{};
    GetCursorPos(&point);
    HMENU menu = CreatePopupMenu();
    const bool enabled = settings.GetBool("dictation_enabled");
    AppendMenuW(menu, MF_STRING | (enabled ? MF_CHECKED : 0), kMenuEnable, L"Enable dictation");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuSettings, L"Settings...");
    AppendMenuW(menu, MF_STRING, kMenuHistory, L"History...");
    AppendMenuW(menu, MF_STRING, kMenuLogs, L"Open logs folder");
    AppendMenuW(menu, MF_STRING | (Autostart::IsEnabled() ? MF_CHECKED : 0), kMenuAutostart,
                L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit");
    SetForegroundWindow(window);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
    // W05-13: the documented TrackPopupMenu dismissal idiom (KB135238):
    // without the WM_NULL follow-up the menu can fail to dismiss on an
    // outside click and/or not re-open on the next right-click until focus
    // is moved elsewhere.
    PostMessageW(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void WindowsTray::Impl::ReaddIcon() {
    // W05-02: after an explorer restart the icon must come back complete -
    // icon, callback message and tooltip. NotifyError used to permanently
    // rewrite icon_data.uFlags to NIF_INFO, so this path re-added a
    // callback-less, icon-less entry; the flags are re-asserted here and
    // NotifyError no longer mutates the shared struct. The mutex guards
    // icon_data against the engine-thread balloon copy.
    std::lock_guard<std::mutex> lock(mutex);
    icon_data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    Shell_NotifyIconW(NIM_DELETE, &icon_data);
    Shell_NotifyIconW(NIM_ADD, &icon_data);
}

namespace Autostart {

bool IsEnabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    BYTE buffer[MAX_PATH * 2];
    DWORD size = sizeof(buffer);
    const LRESULT result =
        RegQueryValueExW(key, kRunValue, nullptr, &type, buffer, &size);
    RegCloseKey(key);
    return result == ERROR_SUCCESS && type == REG_SZ;
}

bool SetEnabled(bool enabled) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    // W05-14: single write. The previous flow first wrote an empty REG_SZ
    // and then overwrote it with the command, so a second-write failure (or
    // a GetModuleFileNameW failure) left an empty-but-"enabled" Run value
    // that IsEnabled() reports as enabled while Windows executes nothing at
    // every logon. Build the command first and write it once; a failure
    // never touches the value.
    LRESULT result = ERROR_SUCCESS;
    if (enabled) {
        wchar_t path[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0 || path[0] == L'\0') {
            RegCloseKey(key);
            return false;
        }
        const std::wstring command = L"\"" + std::wstring(path) + L"\"";
        result = RegSetValueExW(key, kRunValue, 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(command.c_str()),
                                static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteValueW(key, kRunValue);
    }
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

}

WindowsTray::WindowsTray(UiBus& bus, SettingsStore& settings)
    : impl_(std::make_unique<Impl>(bus, settings)) {}

WindowsTray::~WindowsTray() {
    Stop();
}

void WindowsTray::Start() {
    if (impl_->running.exchange(true)) {
        return;
    }
    impl_->thread = std::thread([this] {
        WNDCLASSW window_class{};
        window_class.lpfnWndProc = &Impl::WindowProc;
        window_class.lpszClassName = L"LwfTrayWindow";
        window_class.hInstance = GetModuleHandleW(nullptr);
        RegisterClassW(&window_class);
        impl_->window = CreateWindowExW(0, window_class.lpszClassName, L"", 0, 0, 0, 0, 0,
                                        HWND_MESSAGE, nullptr, window_class.hInstance, nullptr);
        SetWindowLongPtrW(impl_->window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl_.get()));

        // W05-02: NotifyError runs on the engine worker thread and copies
        // icon_data under Impl::mutex; populate and register the icon under
        // the same lock so the struct is never read half-written.
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            NOTIFYICONDATAW& data = impl_->icon_data;
            data.cbSize = sizeof(data);
            data.hWnd = impl_->window;
            data.uID = kIconId;
            data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
            data.uCallbackMessage = kWmTrayIcon;
            // Load our exe icon (resource id 1, followups-6) for the tray; fall
            // back to the stock application icon when the resource is absent.
            // LoadIconW needs a WIDE MAKEINTRESOURCE: IDI_APPLICATION expands to
            // MAKEINTRESOURCEA when UNICODE is not defined, which does not
            // type-match LoadIconW (caught by the G3 zig type-check, 2026-12-19);
            // MAKEINTRESOURCEW(32512) is IDI_APPLICATION's standard resource id.
            data.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
            if (data.hIcon == nullptr) {
                data.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
            }
            wcscpy_s(data.szTip, L"Local WisperFlow");
            Shell_NotifyIconW(NIM_ADD, &data);
        }

        UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

        // W05-12: bounded pump instead of a blocking GetMessageW. When the
        // tray window failed to create there is no window to deliver a
        // posted WM_CLOSE to, so a blocking GetMessageW could never be
        // woken and Stop()'s join() hung forever. The 50 ms
        // MsgWaitForMultipleObjects timeout (the WindowsHotkeyListener::Start
        // idiom) lets the loop observe impl_->running flipping false
        // within 50 ms regardless of whether the window exists.
        bool quit_posted = false;
        while (!quit_posted && impl_->running.load()) {
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) {
                    quit_posted = true;
                    break;
                }
                if (message.message == taskbar_created) {
                    impl_->ReaddIcon();
                }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (quit_posted || !impl_->running.load()) {
                break;
            }
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
        }
        if (!quit_posted) {
            // W05-12: final drain so a WM_CLOSE posted by Stop() still
            // reaches WM_DESTROY (the NIM_DELETE cleanup) even when the
            // running flag flipped between the post and the pump above -
            // the tray window is not left behind on shutdown.
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) {
                    break;
                }
                if (message.message == taskbar_created) {
                    impl_->ReaddIcon();
                }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    });
}

void WindowsTray::Stop() {
    if (!impl_->running.exchange(false)) {
        return;
    }
    if (impl_->window != nullptr) {
        PostMessageW(impl_->window, WM_CLOSE, 0, 0);
    }
    if (impl_->thread.joinable()) {
        impl_->thread.join();
    }
}

void WindowsTray::NotifyError(ErrorCode code, const std::string& detail) {
    const std::int64_t now = GetTickCount64();
    if (!impl_->notify_limiter.Allow(code, now)) {
        return;
    }
    // W05-02: the balloon is sent from a LOCAL copy of the shared struct.
    // The previous code rewrote icon_data.uFlags to NIF_INFO in place, so
    // after an explorer restart ReaddIcon re-added a callback-less,
    // icon-less entry (and the engine-thread mutation raced the tray
    // thread's use of the same struct). The shared icon_data is only copied
    // here, under Impl::mutex; the balloon flags live on the copy.
    NOTIFYICONDATAW data;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        data = impl_->icon_data;
    }
    data.uFlags = NIF_INFO;
    wcsncpy_s(data.szInfo, Utf8ToWide(detail).c_str(), _TRUNCATE);
    wcsncpy_s(data.szInfoTitle, L"Local WisperFlow", _TRUNCATE);
    data.dwInfoFlags = NIIF_ERROR;
    Shell_NotifyIconW(NIM_MODIFY, &data);
    lwf::Log::Error("tray notify: " + std::string(ToString(code)) + " " + detail);
}

void WindowsTray::NotifyInfo(const std::string& title, const std::string& body) {
    NOTIFYICONDATAW data;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        data = impl_->icon_data;
    }
    data.uFlags = NIF_INFO;
    wcsncpy_s(data.szInfo, Utf8ToWide(body).c_str(), _TRUNCATE);
    wcsncpy_s(data.szInfoTitle,
              Utf8ToWide(title.empty() ? std::string("Local WisperFlow") : title).c_str(),
              _TRUNCATE);
    data.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &data);
    lwf::Log::Info("tray notify: " + body);
}
