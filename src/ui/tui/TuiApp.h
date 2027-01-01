#pragma once

// ncurses frontend for the Linux TUI (plan 2026-11-21, change C07).
//
// Rendering and key mapping only: all navigation/editing logic lives in the
// headless-testable SettingsMenuModel. The app has five pages (groups/items,
// line editor, mic picker, log viewer, status+help), a status line, and a key
// bar. F2 persists the config atomically and SIGHUPs the daemon; F10 or q
// quits.
//
// #48 (mic picker): the mic_device row opens a device picker fed by
// lwf::audio::EnumerateCaptureDevices() (full builds; light builds keep the
// free-text editor) and, on full builds, a live level meter (MicPreview over
// a MiniaudioCapture on the highlighted row's device, src/audio/MicPreview
// from #29) so a pick can be verified against real audio before committing.

#include "ui/tui/SettingsMenuModel.h"

// #48: MicPreview.h is portable (IAudioCapture only) and MicPreview.cpp sits
// in lwf_core, so the include is unconditional - only the REAL capture that
// drives the preview (MiniaudioCapture) is FULL-build-only.
#include "audio/MicPreview.h"

#include "core/SttEngineStatus.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#ifdef LWF_BUILD_FULL
#include "audio/MiniaudioCapture.h"
#endif

class ConfigManager;

class TuiApp {
public:
    // Returns the process exit code. config must outlive the app.
    // stats_path feeds the status overlay's "STT engine" row (issue #54) -
    // the daemon's persisted last-engine record.
    TuiApp(ConfigManager& config, std::string log_path, std::string stats_path);
    void SetRestartFn(SettingsMenuModel::RestartFn fn);
    int Run();

private:
    enum class OverlayPage { None, Log, Status, Help };

    void DrawFrame();
    void DrawGroupsItems();
    void DrawEditor();
    void DrawPicker();
    void DrawHotkeyCapture();
    void DrawConfirmRestart();
    void DrawOverlay();
    void DrawKeyBar();
    bool HandleKey(int key);
    bool HandleEditorKey(int key);
    bool HandleHotkeyCaptureKey(int key);
    bool HandleConfirmRestartKey(int key);
    bool HandleOverlayKey(int key);
    bool SaveNow();
    void ShowOverlay(OverlayPage page);
    // Issue #81: while a hotkey capture waits, re-read config.json and the
    // daemon's learn.status at ~5 Hz and feed the model's poll
    // (non-blocking; the loop's idle tick drives it). Waiting implies a
    // clean model, so the reload cannot discard edits.
    void PumpHotkeyCapture();
    // Issue #81: give a (freshly built) model its capture seams - the
    // learn-command sender and the learn-status reader. Called from the
    // constructor and after the r-key model rebuild.
    void WireHotkeyCapture();

    // --- #48 (mic picker) ---------------------------------------------------
    // Refresh the model's device list from the enumeration seam right before
    // Enter could open the picker (an opened audio context per press on the
    // row; cheap and always fresh).
    void RefreshCaptureDevices();
    // --- #85 (press-to-capture hotkey) --------------------------------------
    void RefreshHotkeyCapture();
    // Keep the meter's preview capture in sync with the picker's highlighted
    // row: start/stop/re-target around the picker page's lifetime. Runs from
    // DrawFrame's tick, so the meter follows cursor moves live.
    void EnsurePickerMeter();

    ConfigManager& config_;
    SettingsMenuModel model_;
    SettingsMenuModel::RestartFn restart_fn_;
    std::string log_path_;
    std::string stats_path_;
    OverlayPage overlay_ = OverlayPage::None;
    std::vector<std::string> log_lines_;
    // Issue #54: the daemon's persisted last-engine record, re-read when the
    // status overlay opens (same refresh cadence as the log viewer).
    std::optional<SttEngineStatus> last_engine_;
    std::string status_flash_;
    bool quit_ = false;
    // TUI-04: respects terminal capability and NO_COLOR across all draw paths.
    bool color_ok_ = false;
    // TUI-06: saved terminal cursor position for the inline editor (applied
    // after DrawKeyBar before refresh).
    int editor_cursor_y_ = -1;
    int editor_cursor_x_ = -1;
    // TUI-07: live '/' search filter typing state on Page::Picker.
    bool picker_filter_active_ = false;
    // TUI-09 / TUI-10: scroll state for Help and Log overlays.
    int help_scroll_offset_ = 0;
    int log_scroll_offset_ = 0;
    bool log_follow_tail_ = true;
    // Issue #81: last config re-read of a waiting capture (5 Hz throttle).
    std::chrono::steady_clock::time_point last_capture_poll_{};
    // Issue #81: <data dir>/learn.status - the daemon's line for the latest
    // learn request, polled at the same time as the config re-read.
    std::string learn_status_path_;

    // --- #48 (mic picker) ---------------------------------------------------
    // The meter's preview (full builds only - MicPreview is portable but the
    // real capture it needs is MiniaudioCapture; a light build shows the
    // honest "no meter in this build" line instead). The device name the
    // running preview targets ("" = session default) and the reason a meter
    // could not start, for the same honest line.
    std::unique_ptr<MicPreview> picker_preview_;
    std::string preview_device_;
    std::string meter_error_;
};
