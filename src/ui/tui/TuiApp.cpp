#include "ui/tui/TuiApp.h"

#include "audio/CaptureDevices.h"
#include "os/LinuxAudioDevices.h"
#include "os/LinuxHotkeyEvdev.h"
#include "os/LinuxCleanupPrompts.h"
#include "os/LinuxSecrets.h"
#include "stt/cloud/ProviderLanguages.h"
#ifdef LWF_HAVE_CURL
#include "stt/cloud/CurlHttpClient.h"
#endif
#include "core/ConfigManager.h"
#include "core/Log.h"
#include "core/StatsStore.h"
#include "os/LinuxHotkeyCapture.h"
#include "cli/TriggerSocket.h"
#include "os/DataDir.h"
#include "os/LinuxPlatform.h"

#ifdef LWF_BUILD_FULL
#include "audio/MiniaudioCapture.h"
#endif

#include <ncursesw/ncurses.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <poll.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

// Layout: rows 0..h-3 are the main pane, row h-2 the status line, row h-1
// the key bar. The items pane starts at SettingsMenuModel::kItemPaneX and
// shows a group's rows once a group is open; W06-2: every drawn line is
// fitted to the REAL terminal width - the advertised 80x24 minimum fits.
constexpr int kKeyBarHeight = 1;
constexpr int kStatusHeight = 1;
// P2-9 (FR-17): the minimum usable size - below it the TUI shows a clear
// message instead of a corrupt layout.
constexpr int kMinCols = 80;
constexpr int kMinRows = 24;

// W06-7 (post-fix wave): getch runs in poll mode - it returns ERR after
// this many idle milliseconds, so the input loop can observe the SIGINT/
// SIGTERM flag while still blocking (no busy spin) between keys.
constexpr int kPollMs = 50;

// Issue #81: a waiting hotkey capture re-reads config.json at ~5 Hz - far
// faster than the daemon's 10 s learn budget, cheap (one small JSON read).
constexpr std::chrono::milliseconds kCapturePollInterval{200};

// P2-9 (audit L2): endwin() on EVERY exit path - normal quit, the
// exception path, and stack unwinding past a throwing draw call. Without
// this a throw left the terminal raw and the user's shell broken.
struct NcursesGuard {
    bool active = false;
    ~NcursesGuard() {
        if (active) {
            endwin();
        }
    }
};

// W06-7: the TUI's own SIGINT/SIGTERM disposition. raw() delivers Ctrl-C
// from the terminal as a plain byte (mapped to the quit flow in
// HandleKey), but an EXTERNAL kill -TERM/-INT (second tab, session
// manager) hit the default disposition: the process died without endwin,
// leaving the launching shell's terminal raw. The handler only sets an
// async-signal-safe flag - no ncurses calls; the input loop performs the
// actual exit so the terminal is restored in an orderly curses state.
volatile std::sig_atomic_t g_tui_signal_quit = 0;

extern "C" void TuiSignalHandler(int) {
    g_tui_signal_quit = 1;
}

void InstallTuiSignalHandlers() {
    struct sigaction action{};
    action.sa_handler = &TuiSignalHandler;
    // No SA_RESTART: a signal must also interrupt a blocking read inside
    // getch so the flag is observed immediately, not after the next key.
    ::sigemptyset(&action.sa_mask);
    ::sigaction(SIGINT, &action, nullptr);
    ::sigaction(SIGTERM, &action, nullptr);
}

// Issue #81: the model's learn-command sender. Only the daemon owns the X11
// keyboard grab, so the TUI asks it over the trigger socket; the ack just
// says the command was queued. An X11 hotkey backend is a precondition the
// TUI can see itself (its session has none on Wayland-native/headless), so
// that hopeless case fails at once instead of after the capture window.
bool DaemonLearnBackendReady(const SettingsStore& store) {
    const auto caps = lwf::linuxplatform::ProbeCapabilities();
    if (caps.x11_hotkey) {
        return true;
    }
    return store.GetBool("hotkey_evdev_enabled") && caps.evdev_hotkey;
}

std::string SendLearnHotkeyCommand(bool evdev_enabled) {
    const auto caps = lwf::linuxplatform::ProbeCapabilities();
    if (!caps.x11_hotkey && !(evdev_enabled && caps.evdev_hotkey)) {
        return "hotkey capture needs the X11 or evdev hotkey backend (none in this session)";
    }
    const lwf::cli::trigger::ClientResult result =
        lwf::cli::trigger::Send(lwf::cli::trigger::Command::LearnHotkey, 5000);
    return lwf::cli::trigger::LearnHotkeyRefusalReason(result);
}


// TUI-09: shared help lines so DrawOverlay and HandleOverlayKey share exact
// row counts for scrollable Help navigation.
const std::vector<std::string>& HelpLines() {
    static const std::vector<std::string> kLines = {
        "j/k or arrows   move cursor up/down",
        "Home / End / G  jump to first / last row",
        "PgUp / PgDn     page up / page down",
        "Tab             switch between Groups and Items panes",
        "Enter / l       open group / edit value / toggle bool",
        "h / Esc / Bksp  back / cancel",
        "                mic row: pick from device list + live meter",
        "                stt_provider: pick local / gnani / elevenlabs / muse",
        "                hotkey rows: capture ('p' presets, 'c' clear, 'd' default)",
        "                Capture Hotkey row: daemon learn (X11/evdev) or presets",
        "/ (in picker)   filter picker options live (Esc clears filter)",
        "Editor keys     Left/Right/Home/End move, Ctrl+U clear, Ctrl+W del word",
        "K               manage cloud API keys in TUI (secrets.env 0600)",
        "P               manage cleanup LLM prompts / modes (applies live)",
        "m               open microphone device picker (r refreshes, t types name)",
        "g               open provider-aware language picker (r refreshes, t custom)",
        "p / c / d       hotkey presets / clear binding / reset to default",
        "F2 or s         save + reload daemon (SIGHUP)",
        "F5 or R         restart daemon (asks when unsaved)",
        "r               reload from disk (asks when unsaved)",
        "L               log viewer (scrollable with Up/Down/PgUp/PgDn/Home/End)",
        "i               status overlay",
        "? or F1         this help screen",
        "Z               sleep daemon (unload models; hotkey wakes)",
        "Q               shut down daemon completely (two-press confirm)",
        "q / F10         close TUI (asks when unsaved)",
        "[applies now]   the daemon reloads this key live (SIGHUP)",
        "[restart]       this key applies after a daemon restart",
        "[!]             two hotkey roles share the same binding",
        "* (gutter)      key has unsaved edits since last save",
    };
    return kLines;
}

// Count UTF-8 code points (lead bytes) in [0, byte_end).
int Utf8Cols(const std::string& s, std::size_t byte_end) {
    const std::size_t lim = std::min(byte_end, s.size());
    int cols = 0;
    for (std::size_t i = 0; i < lim; ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            ++cols;
        }
    }
    return cols;
}

// Advance byte index by `skip_cols` UTF-8 characters.
std::size_t Utf8AdvanceCols(const std::string& s, std::size_t start_byte, int skip_cols) {
    std::size_t i = std::min(start_byte, s.size());
    int moved = 0;
    while (i < s.size() && moved < skip_cols) {
        ++i;
        while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) {
            ++i;
        }
        ++moved;
    }
    return i;
}

}  // namespace

// #48 (mic picker): the meter's preview capture runs at the engine's rate
// (16 kHz mono) - the level the bar shows is the same signal dictation
// records.
constexpr std::uint32_t kMeterSampleRate = 16000;

// #48 (mic picker): the level bar's width in columns and the hint
// thresholds - clipping near full scale, too-quiet at the floor. The
// thresholds mirror the quiet-speech amplitude floor class (a sustained
// meter under 2% of full scale is inaudible to the engine as speech).
constexpr int kMeterColumns = 24;
constexpr float kClippingLevel = 0.98f;
constexpr float kTooQuietLevel = 0.02f;

TuiApp::TuiApp(ConfigManager& config, std::string log_path, std::string stats_path)
    : config_(config),
      model_(config.Store()),
      log_path_(std::move(log_path)),
      stats_path_(std::move(stats_path)),
      learn_status_path_(lwf::linuxplatform::LearnStatusPath(GetDataDir())) {
    // #48 (mic picker): seed the device list once at startup so the very
    // first picker open is not the only one without data; RefreshCaptureDevices()
    // re-enumerates right before every open (device hotplug included).
    RefreshCaptureDevices();
    RefreshHotkeyCapture();
    WireHotkeyCapture();
}

void TuiApp::SetRestartFn(SettingsMenuModel::RestartFn fn) {
    restart_fn_ = std::move(fn);
    model_.SetRestartFn(restart_fn_);
}

void TuiApp::ShowOverlay(OverlayPage page) {
    overlay_ = page;
    if (page == OverlayPage::Log) {
        log_lines_ = SettingsMenuModel::TailFile(log_path_, 200);
        log_scroll_offset_ = 0;
        log_follow_tail_ = true;
    } else if (page == OverlayPage::Help) {
        help_scroll_offset_ = 0;
    }
    if (page == OverlayPage::Status) {
        // Issue #54: re-read the daemon's persisted last-engine record when
        // the overlay opens (the same cadence as the log viewer's refresh).
        // A disabled store never records from here - this is a read.
        last_engine_.reset();
        StatsStore stats(stats_path_, /*enabled=*/false);
        last_engine_ = stats.LastEngine();
    }
}

bool TuiApp::SaveNow() {
    // UP-N12 (P2-9, FR-17): the save's failure is a first-class result. A
    // failed persist keeps the unsaved flag (the model says so in the status
    // line) instead of the old unconditional "saved".
    const bool saved = config_.Save();
    bool daemon_reloaded = false;
    if (saved) {
        const int pid = lwf::linuxplatform::ReadDaemonPid();
        daemon_reloaded = pid > 0 && lwf::linuxplatform::SendReloadToDaemon(pid);
        if (daemon_reloaded) {
            lwf::Log::Info("config saved by TUI; SIGHUP sent to daemon " + std::to_string(pid));
        }
    } else {
        lwf::Log::Error("config save failed (TUI)");
        status_flash_ = "save failed; changes still unsaved";
    }
    model_.MarkSaved(saved, daemon_reloaded);
    return saved;
}

int TuiApp::Run() {
    // ncursesw uses the active C locale to decode/measure multibyte UTF-8
    // text. Set it before initscr() so drawing, cursor placement and the
    // menu's UTF-8 editing all share the user's configured terminal locale.
    if (std::setlocale(LC_ALL, "") == nullptr) {
        std::fprintf(stderr,
                     "local-wisper-flow: could not activate the environment locale; "
                     "Unicode TUI rendering may be limited\n");
    }
    initscr();
    // R09-6: ncurses' default ESCDELAY is 1000ms, so every lone Esc (cancel
    // editor / go back) stalled the UI for a full second. 25ms still catches
    // real escape sequences (terminals send them in one burst); a user-set
    // $ESCDELAY (also read by ncurses itself) always wins.
    if (std::getenv("ESCDELAY") == nullptr) {
        set_escdelay(25);
    }
    NcursesGuard guard;
    guard.active = true;
    raw();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    // W06-7: poll mode - getch returns ERR after kPollMs when idle
    // instead of blocking forever, so the loop below can observe the
    // SIGINT/SIGTERM flag (key delivery itself is unchanged).
    timeout(kPollMs);
    // P2-9 (FR-17): NO_COLOR is respected - https://no-color.org; color is
    // never the only signal anyway (">" markers, [ok]/[FAIL] text).
    const char* no_color = std::getenv("NO_COLOR");
    color_ok_ = has_colors() && (no_color == nullptr || no_color[0] == '\0');
    if (color_ok_) {
        start_color();
        use_default_colors();
        init_pair(1, COLOR_CYAN, -1);     // selection
        init_pair(2, COLOR_YELLOW, -1);   // status / dirty
        init_pair(3, COLOR_GREEN, -1);    // on / saved / applies-now / current
        init_pair(4, COLOR_MAGENTA, -1);  // restart-required marker
        init_pair(5, COLOR_RED, -1);      // error / conflict / clipping
    }

    // W06-7: the handler only flips an async-signal-safe flag; installed
    // here, before the input loop starts polling it.
    InstallTuiSignalHandlers();

    int exit_code = 0;
    try {
        while (!quit_) {
            // W06-7: clean exit on an external SIGINT/SIGTERM. endwin() is
            // called explicitly here - the guard would run it AFTER this
            // function's return value is computed, which is too late for
            // the stderr note (it must land on the restored terminal, not
            // inside the curses screen, where endwin would wipe it). Exit
            // 0: the signal is not the user's confirmable quit (FR-17).
            if (g_tui_signal_quit != 0) {
                guard.active = false;  // manual endwin() below
                endwin();
                if (model_.dirty()) {
                    std::fprintf(stderr,
                                 "local-wisper-flow: terminated by signal; unsaved settings "
                                 "edits were discarded\n");
                }
                return 0;
            }
            PumpHotkeyCapture();
            DrawFrame();
            int key = getch();
            if (key == ERR) {
                // W06-7 turned ERR into the common idle tick, so R09-3's
                // stdin-gone detection needs a disambiguation: ERR while
                // input is instantly available means read() returned 0/EIO
                // - the launching terminal was closed for good. Quitting is
                // the safer recovery for a daemon-attached TUI: idling
                // would draw forever to a dead terminal. Same exit-code
                // contract as a user quit.
                struct pollfd probe{};
                probe.fd = STDIN_FILENO;
                probe.events = POLLIN;
                const int ready = ::poll(&probe, 1, 0);
                if (ready > 0 && (probe.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                    // Input is pending: either it raced in right after the
                    // tick (pick it up below), or the stream is at EOF and
                    // a zero-timeout getch returns no data.
                    nodelay(stdscr, TRUE);
                    const int pending = getch();
                    timeout(kPollMs);  // nodelay(FALSE) would block forever
                    if (pending == ERR) {
                        // Readable but no data: read() returns 0 - EOF.
                        quit_ = true;
                        exit_code = model_.dirty() ? 2 : 0;
                        break;
                    }
                    key = pending;
                } else {
                    continue;  // plain poll tick - nothing to do
                }
            }
            // A real key consumes the one-shot status flash (it stays
            // visible across the idle ticks until the next key, exactly as
            // it did with the old blocking getch).
            status_flash_.clear();
            if (key == KEY_RESIZE) {
                continue;  // redraw at the new size on the next pass
            }
            if (overlay_ != OverlayPage::None) {
                if (!HandleOverlayKey(key)) {
                    quit_ = true;
                    exit_code = model_.dirty() ? 2 : 0;
                }
                continue;
            }
            if (model_.page() == SettingsMenuModel::Page::Editor) {
                if (!HandleEditorKey(key)) {
                    quit_ = true;
                    exit_code = model_.dirty() ? 2 : 0;
                }
                continue;
            }
            if (model_.page() == SettingsMenuModel::Page::HotkeyCapture) {
                if (!HandleHotkeyCaptureKey(key)) {
                    quit_ = true;
                    exit_code = model_.dirty() ? 2 : 0;
                }
                continue;
            }
            if (model_.page() == SettingsMenuModel::Page::ConfirmRestart) {
                if (!HandleConfirmRestartKey(key)) {
                    quit_ = true;
                    exit_code = model_.dirty() ? 2 : 0;
                }
                continue;
            }
            if (!HandleKey(key)) {
                quit_ = true;
                exit_code = model_.dirty() ? 2 : 0;
            }
        }
    } catch (...) {
        // audit L2: the guard's destructor runs endwin() while unwinding, so
        // the terminal is restored before the exception surfaces in main().
        throw;
    }
    return exit_code;
}

bool TuiApp::HandleKey(int key) {
    // Issue #81: while a capture waits, the daemon owns the keyboard - a key
    // that reaches the TUI was pressed outside the grab. Esc ends the wait;
    // every other key (including the frontend shortcuts below, which bypass
    // the model) is swallowed so nothing moves under the capture.
    if (model_.learn_state() == SettingsMenuModel::LearnState::Waiting) {
        if (key == 27) {
            model_.CancelHotkeyCapture();
        }
        return true;
    }
    if (model_.page() != SettingsMenuModel::Page::Picker) {
        picker_filter_active_ = false;
    }
    // TUI-07: live '/' search filter inside Page::Picker.
    if (model_.page() == SettingsMenuModel::Page::Picker) {
        if (picker_filter_active_) {
            if (key == 27) {  // Esc clears filter and exits filter mode
                model_.ClearPickerFilter();
                picker_filter_active_ = false;
                return true;
            }
            if (key == KEY_ENTER || key == '\n' || key == '\r') {
                picker_filter_active_ = false;
                return true;
            }
            if (key == KEY_BACKSPACE || key == 127) {
                model_.PickerFilterBackspace();
                return true;
            }
            if (key == 21) {  // Ctrl+U clears filter text
                model_.ClearPickerFilter();
                return true;
            }
            if (key == KEY_UP) {
                model_.Apply(SettingsMenuModel::Action::Up);
                return true;
            }
            if (key == KEY_DOWN) {
                model_.Apply(SettingsMenuModel::Action::Down);
                return true;
            }
            if (key == KEY_PPAGE) {
                model_.Apply(SettingsMenuModel::Action::PageUp);
                return true;
            }
            if (key == KEY_NPAGE) {
                model_.Apply(SettingsMenuModel::Action::PageDown);
                return true;
            }
            if (key >= 32 && key < 256) {
                model_.PickerFilterInsertByte(static_cast<char>(key));
                return true;
            }
            return true;
        }
        if (key == '/') {
            picker_filter_active_ = true;
            return true;
        }
        if (key == 27 && !model_.picker_filter().empty()) {
            model_.ClearPickerFilter();
            return true;
        }
    }
    // TUI-12: Tab switches cleanly between Groups and Items panes.
    if (key == '\t') {
        if (model_.page() == SettingsMenuModel::Page::Groups) {
            model_.Apply(SettingsMenuModel::Action::Enter);
        } else if (model_.page() == SettingsMenuModel::Page::Items) {
            model_.Apply(SettingsMenuModel::Action::Back);
        }
        return true;
    }
    // TUI-12: Home / End / G jump to top or bottom of the active list.
    if (key == KEY_HOME) {
        for (int i = 0; i < 64; ++i) {
            model_.Apply(SettingsMenuModel::Action::PageUp);
        }
        return true;
    }
    if (key == KEY_END || key == 'G') {
        for (int i = 0; i < 64; ++i) {
            model_.Apply(SettingsMenuModel::Action::PageDown);
        }
        return true;
    }
    SettingsMenuModel::Action action;
    switch (key) {
        case KEY_UP:
        case 'k':
            action = SettingsMenuModel::Action::Up;
            break;
        case KEY_DOWN:
        case 'j':
            action = SettingsMenuModel::Action::Down;
            break;
        case KEY_PPAGE:
            action = SettingsMenuModel::Action::PageUp;
            break;
        case KEY_NPAGE:
            action = SettingsMenuModel::Action::PageDown;
            break;
        case KEY_ENTER:
        case '\n':
        case '\r':
        case KEY_RIGHT:
        case 'l':
            action = SettingsMenuModel::Action::Enter;
            break;
        case KEY_BACKSPACE:
        case 127:
        case KEY_LEFT:
        case 'h':
        case 27:  // Esc
            action = SettingsMenuModel::Action::Back;
            break;
        case 'p':
            action = SettingsMenuModel::Action::OpenPresets;
            break;
        case 'c':
            action = SettingsMenuModel::Action::ClearBinding;
            break;
        case 'd':
            action = SettingsMenuModel::Action::ResetDefault;
            break;
        case KEY_F(5):
        case 'R': {
            const std::string result = model_.Apply(SettingsMenuModel::Action::RestartDaemon);
            if (result != "confirm-restart") {
                status_flash_ = result;
            }
            return true;
        }
        case KEY_F(2):
        case 's': {
            const std::string result = model_.Apply(SettingsMenuModel::Action::Save);
            if (result == "save") {
                SaveNow();
            }
            return true;
        }
        case 'm': {
            if (model_.page() == SettingsMenuModel::Page::Groups ||
                model_.page() == SettingsMenuModel::Page::Items) {
                RefreshCaptureDevices();
                model_.Apply(SettingsMenuModel::Action::OpenMicPicker);
                if (model_.page() == SettingsMenuModel::Page::Editor) {
                    curs_set(1);
                }
            }
            return true;
        }
        case 'K':
            if (model_.page() == SettingsMenuModel::Page::Groups ||
                model_.page() == SettingsMenuModel::Page::Items ||
                model_.page() == SettingsMenuModel::Page::Picker) {
                model_.Apply(SettingsMenuModel::Action::OpenApiKeys);
            }
            return true;
        case 'P':
            if (model_.page() == SettingsMenuModel::Page::Groups ||
                model_.page() == SettingsMenuModel::Page::Items ||
                model_.page() == SettingsMenuModel::Page::Picker) {
                model_.Apply(SettingsMenuModel::Action::OpenCleanupPrompts);
            }
            return true;
        case 'Z':
            if (model_.page() == SettingsMenuModel::Page::Groups ||
                model_.page() == SettingsMenuModel::Page::Items ||
                model_.page() == SettingsMenuModel::Page::Picker) {
                status_flash_ = model_.Apply(SettingsMenuModel::Action::SleepDaemon);
            }
            return true;
        case 'Q':
            if (model_.page() == SettingsMenuModel::Page::Groups ||
                model_.page() == SettingsMenuModel::Page::Items ||
                model_.page() == SettingsMenuModel::Page::Picker) {
                const std::string res = model_.Apply(SettingsMenuModel::Action::QuitDaemon);
                status_flash_ = (res == "confirm-quit-daemon") ? model_.status() : res;
            }
            return true;
        case 'g':
            if (model_.page() == SettingsMenuModel::Page::Groups ||
                model_.page() == SettingsMenuModel::Page::Items ||
                model_.page() == SettingsMenuModel::Page::Picker) {
                status_flash_ = model_.Apply(SettingsMenuModel::Action::OpenLanguagePicker);
            }
            return true;
        case 'e':
            if (model_.page() == SettingsMenuModel::Page::Picker &&
                model_.picker_kind() == SettingsMenuModel::PickerKind::CleanupPrompt) {
                model_.Apply(SettingsMenuModel::Action::EditPrompt);
            }
            return true;
        case 'x':
        case KEY_DC:
            if (model_.page() == SettingsMenuModel::Page::Picker &&
                model_.picker_kind() == SettingsMenuModel::PickerKind::CleanupPrompt) {
                model_.Apply(SettingsMenuModel::Action::DeletePrompt);
            }
            return true;
        case 't': {
            if (model_.page() == SettingsMenuModel::Page::Picker &&
                model_.picker_kind() == SettingsMenuModel::PickerKind::MicDevice) {
                model_.SwitchMicPickerToTextEditor();
                curs_set(1);
            } else if (model_.page() == SettingsMenuModel::Page::Picker &&
                       model_.picker_kind() == SettingsMenuModel::PickerKind::Language) {
                model_.SwitchLanguagePickerToTextEditor();
                curs_set(1);
            }
            return true;
        }
        case 'r': {
            if (model_.page() == SettingsMenuModel::Page::Picker &&
                model_.picker_kind() == SettingsMenuModel::PickerKind::Language) {
                status_flash_ = model_.RefreshLanguagePicker();
                return true;
            }
            if (model_.page() == SettingsMenuModel::Page::Picker &&
                model_.picker_kind() == SettingsMenuModel::PickerKind::MicDevice) {
                auto devices = lwf::audio::EnumerateCaptureDevices();
                if (devices.empty()) {
                    devices = lwf::linuxaudio::EnumerateLinuxCaptureDevices();
                }
                status_flash_ = model_.RefreshDevicePicker(devices);
                return true;
            }
            const std::string result = model_.Apply(SettingsMenuModel::Action::ReloadFromDisk);
            if (result == "confirm-reload") {
                // W06-5: reloading would discard unsaved edits - ask first,
                // the same double-press rule quitting uses (FR-17 parity).
                status_flash_ = "unsaved changes - press r again to discard them, or F2 to save";
                return true;
            }
            if (result == "reload") {
                config_.Reload();
                // Rebuild the model against the reloaded store.
                model_.~SettingsMenuModel();
                new (&model_) SettingsMenuModel(config_.Store());
                // #48 (mic picker): the placement-new model starts without
                // the device list (the ctor's seeding is not re-run) - re-seed
                // it so the next mic_device open still offers the picker
                // instead of silently falling back to free text.
                RefreshCaptureDevices();
                RefreshHotkeyCapture();
                // Issue #81: the same goes for the capture's seams.
                WireHotkeyCapture();
                if (restart_fn_) {
                    model_.SetRestartFn(restart_fn_);
                }
                // W06-5: say what actually loaded. SettingsStore::Load moves
                // a corrupt file aside and reverts to the .bak or factory
                // defaults (R02-3/R02-6) - the daemon's SIGHUP path surfaces
                // exactly this (R16-2), so a revert must never look like a
                // clean reload here either. On the corrupt path
                // LoadedExistingFile() distinguishes backup-restored from
                // plain defaults (a clean load never sets
                // CorruptOnLastLoad).
                if (config_.Store().CorruptOnLastLoad()) {
                    status_flash_ = config_.Store().LoadedExistingFile()
                                        ? "settings file was corrupt - backup restored"
                                        : "settings file was corrupt - defaults shown";
                } else {
                    const std::vector<std::string> clamped =
                        config_.Store().ClampedOnLastLoad();
                    status_flash_ = clamped.empty()
                                        ? "reloaded from disk"
                                        : "reloaded from disk; " +
                                              std::to_string(clamped.size()) +
                                              " values clamped to range";
                }
            }
            return true;
        }
        case 'L':
            ShowOverlay(OverlayPage::Log);
            return true;
        case 'i':
            ShowOverlay(OverlayPage::Status);
            return true;
        case '?':
        case KEY_F(1):
            ShowOverlay(OverlayPage::Help);
            return true;
        case KEY_F(10):
        case 'q':
        case 3:  // Ctrl-C - raw() delivers it as a plain byte, so it gets
                // the same confirm-then-quit flow as q/F10 (W06-7) instead
                // of being swallowed silently.
        {
            // P2-9 (FR-17): quitting with unsaved changes asks first - the
            // model returns "confirm-quit" once, the second press quits.
            const std::string result = model_.Apply(SettingsMenuModel::Action::Quit);
            if (result == "confirm-quit") {
                status_flash_ =
                    "unsaved changes - press q again to quit without saving, or F2 to save";
                return true;
            }
            return result == "quit" ? false : true;
        }
        default:
            return true;
    }
    // #48 (mic picker): Enter on the mic_device row is about to open the
    // picker (the model decides based on the injected list) - refresh the
    // enumerated devices first so a hotplugged microphone shows up without
    // restarting the TUI. Cheap (one audio-context enumeration) and only on
    // this key.
    if (action == SettingsMenuModel::Action::Enter &&
        model_.page() == SettingsMenuModel::Page::Items) {
        const auto& rows = model_.item_rows();
        if (model_.item_cursor() >= 0 &&
            model_.item_cursor() < static_cast<int>(rows.size())) {
            if (rows[model_.item_cursor()].key == "mic_device") {
                RefreshCaptureDevices();
            } else if (rows[model_.item_cursor()].is_action &&
                       rows[model_.item_cursor()].label == "Capture Hotkey") {
                RefreshHotkeyCapture();
                model_.SetDaemonLearnAvailable(DaemonLearnBackendReady(config_.Store()));
            } else if (lwf::linuxhotkey::IsCaptureHotkeyKey(rows[model_.item_cursor()].key)) {
                RefreshHotkeyCapture();
            }
        }
    }
    model_.Apply(action);
    return true;
}

bool TuiApp::HandleEditorKey(int key) {
    switch (key) {
        case KEY_ENTER:
        case '\n':
        case '\r': {
            const auto error = model_.CommitEditor();
            if (error.has_value()) {
                status_flash_ = *error;
                return true;
            }
            curs_set(0);
            return true;
        }
        case KEY_F(2):
        case KEY_F(10): {
            // R09-4: the key bar advertises F2 (save) and F10 (quit) on the
            // editor page too - honor them: commit the draft first (an
            // invalid draft blocks with the commit error and keeps the
            // editor open, same as pressing Enter), then run the normal
            // save/quit flow on the items page.
            const bool save = key == KEY_F(2);
            const auto error = model_.CommitEditor();
            if (error.has_value()) {
                status_flash_ = *error;
                return true;
            }
            curs_set(0);
            return HandleKey(save ? KEY_F(2) : KEY_F(10));
        }
        case KEY_LEFT:
            model_.EditorMoveLeft();
            return true;
        case KEY_RIGHT:
            model_.EditorMoveRight();
            return true;
        case KEY_HOME:
        case 1:  // Ctrl+A
            model_.EditorMoveHome();
            return true;
        case KEY_END:
        case 5:  // Ctrl+E
            model_.EditorMoveEnd();
            return true;
        case KEY_DC:
            model_.EditorDeleteChar();
            return true;
        case 21:  // Ctrl+U: clear line
            model_.EditorClearLine();
            return true;
        case 23:  // Ctrl+W: delete previous word
            model_.EditorDeleteWord();
            return true;
        case 11:  // Ctrl+K: kill to end of line
            model_.EditorKillToEnd();
            return true;
        case KEY_BACKSPACE:
        case 127:
            // P2-9 (audit L1): one CHARACTER per press, not one byte - the
            // model strips the UTF-8 continuation bytes back to the lead.
            model_.EditorBackspaceChar();
            return true;
        case 27:  // Esc
            model_.Apply(SettingsMenuModel::Action::Back);
            curs_set(0);
            return true;
        default:
            // P2-9 (audit L1): UTF-8 input. ncurses hands us the raw bytes of
            // a multibyte character one getch() at a time (128..255 in raw
            // mode), so every byte >= 32 joins the draft; the schema-side
            // type validation still runs on commit.
            if (key >= 32 && key < 256) {
                model_.EditorInsertByte(static_cast<char>(key));
            }
            return true;
    }
}

bool TuiApp::HandleHotkeyCaptureKey(int key) {
    switch (key) {
        case 'e':
        case 't':
            model_.SwitchCaptureToTextEditor();
            return true;
        case 'p':
            model_.Apply(SettingsMenuModel::Action::OpenPresets);
            return true;
        case 'c':
            model_.Apply(SettingsMenuModel::Action::ClearBinding);
            return true;
        case 'd':
            model_.Apply(SettingsMenuModel::Action::ResetDefault);
            return true;
        case 27:  // Esc
            model_.Apply(SettingsMenuModel::Action::Back);
            return true;
        case KEY_ENTER:
        case '\n':
        case '\r': {
            if (model_.capture_has_result() && model_.capture_error().empty()) {
                model_.Apply(SettingsMenuModel::Action::Enter);
                return true;
            }
            status_flash_ = "press the hotkey chord now (Escape cancels, 10 s timeout)...";
            DrawFrame();
            const lwf::linuxhotkey::CaptureResult cap = lwf::linuxhotkey::CaptureNextChord();
            status_flash_.clear();
            if (cap.status == lwf::linuxhotkey::CaptureStatus::Captured) {
                model_.SetCapturedChord(cap.binding);
            } else if (cap.status == lwf::linuxhotkey::CaptureStatus::Unavailable) {
                model_.SwitchCaptureToTextEditor();
                status_flash_ = cap.message;
            } else {
                model_.SetCaptureCancelled(cap.message);
            }
            return true;
        }
        case KEY_F(2):
            if (model_.capture_has_result() && model_.capture_error().empty()) {
                model_.Apply(SettingsMenuModel::Action::Enter);
            }
            return HandleKey(KEY_F(2));
        case KEY_F(5):
        case 'R':
            return HandleKey(key);
        case KEY_F(10):
            return HandleKey(KEY_F(10));
        default:
            return true;
    }
}

bool TuiApp::HandleConfirmRestartKey(int key) {
    switch (key) {
        case 's': {
            const bool saved = SaveNow();
            status_flash_ = model_.ResolveConfirmRestart(saved);
            return true;
        }
        case 'd': {
            config_.Reload();
            status_flash_ = model_.DiscardAndRestart();
            return true;
        }
        case 27:  // Esc
        case 'n':
            status_flash_ = model_.CancelConfirmRestart();
            return true;
        case KEY_F(10):
        case 'q':
            model_.CancelConfirmRestart();
            return HandleKey(key);
        default:
            return true;
    }
}

bool TuiApp::HandleOverlayKey(int key) {
    if (key == 'L' && overlay_ == OverlayPage::Log) {
        ShowOverlay(OverlayPage::Log);  // refresh
        return true;
    }
    if (key == 'q' || key == 27 /* Esc */) {
        overlay_ = OverlayPage::None;
        return true;
    }
    if (key == KEY_F(10)) {
        // W06-1: the overlay's key bar advertises "F10: quit", but returning
        // false here quit IMMEDIATELY - bypassing the FR-17 unsaved-changes
        // confirmation every other quit path enforces. Close the overlay and
        // run the same quit path as the main view: dirty -> "confirm-quit"
        // flash once (the overlay closes so the user sees it), second press
        // quits.
        overlay_ = OverlayPage::None;
        return HandleKey(KEY_F(10));
    }
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);
    (void)width;
    const int visible = std::max(1, height - 4);
    if (overlay_ == OverlayPage::Help) {
        const int total = static_cast<int>(HelpLines().size());
        const int max_scroll = std::max(0, total - visible);
        switch (key) {
            case KEY_UP:
            case 'k':
                help_scroll_offset_ = std::max(0, help_scroll_offset_ - 1);
                break;
            case KEY_DOWN:
            case 'j':
                help_scroll_offset_ = std::min(max_scroll, help_scroll_offset_ + 1);
                break;
            case KEY_PPAGE:
                help_scroll_offset_ = std::max(0, help_scroll_offset_ - visible);
                break;
            case KEY_NPAGE:
                help_scroll_offset_ = std::min(max_scroll, help_scroll_offset_ + visible);
                break;
            case KEY_HOME:
            case 'g':
                help_scroll_offset_ = 0;
                break;
            case KEY_END:
            case 'G':
                help_scroll_offset_ = max_scroll;
                break;
            default:
                break;
        }
        return true;
    }
    if (overlay_ == OverlayPage::Log) {
        const int total = static_cast<int>(log_lines_.size());
        const int max_scroll = std::max(0, total - visible);
        if (log_follow_tail_) {
            log_scroll_offset_ = max_scroll;
        }
        switch (key) {
            case KEY_UP:
            case 'k':
                log_scroll_offset_ = std::max(0, log_scroll_offset_ - 1);
                log_follow_tail_ = (log_scroll_offset_ >= max_scroll);
                break;
            case KEY_DOWN:
            case 'j':
                log_scroll_offset_ = std::min(max_scroll, log_scroll_offset_ + 1);
                log_follow_tail_ = (log_scroll_offset_ >= max_scroll);
                break;
            case KEY_PPAGE:
                log_scroll_offset_ = std::max(0, log_scroll_offset_ - visible);
                log_follow_tail_ = (log_scroll_offset_ >= max_scroll);
                break;
            case KEY_NPAGE:
                log_scroll_offset_ = std::min(max_scroll, log_scroll_offset_ + visible);
                log_follow_tail_ = (log_scroll_offset_ >= max_scroll);
                break;
            case KEY_HOME:
            case 'g':
                log_scroll_offset_ = 0;
                log_follow_tail_ = (max_scroll == 0);
                break;
            case KEY_END:
            case 'G':
                log_scroll_offset_ = max_scroll;
                log_follow_tail_ = true;
                break;
            default:
                break;
        }
        return true;
    }
    return true;
}

void TuiApp::WireHotkeyCapture() {
    const std::string secrets_path = lwf::secrets::SecretsPath(GetDataDir());
    model_.SetEnvChecker([secrets_path](const char* name) {
        return name != nullptr && lwf::secrets::HasSecret(name, secrets_path);
    });
    model_.SetSecretCallbacks(
        [secrets_path](const std::string& env_name) {
            return lwf::secrets::ResolveSecret(env_name, secrets_path);
        },
        [secrets_path](const std::string& env_name, const std::string& value) {
            return lwf::secrets::SaveSecret(env_name, value, secrets_path);
        });
    const std::string data_dir = GetDataDir();
    model_.SetCleanupPromptCallbacks(
        [data_dir]() { return lwf::prompts::LoadPrompts(data_dir); },
        [data_dir](const lwf::prompts::CleanupPromptStore& store, std::string& err) {
            if (!lwf::prompts::SavePrompts(data_dir, store, err)) {
                return false;
            }
            const int pid = lwf::linuxplatform::ReadDaemonPid();
            if (pid > 0) {
                lwf::linuxplatform::SendReloadToDaemon(pid);
            }
            return true;
        });
    model_.SetLanguageFetchFn([secrets_path](const std::string& provider) {
        const std::string norm = lwf::stt::NormalizeProviderName(provider);
        if (norm == "local") {
            return lwf::stt::FetchProviderLanguages(norm, "", nullptr);
        }
        const std::string env_name = lwf::stt::ApiKeyEnvForProvider(norm);
        const std::string api_key =
            env_name.empty() ? std::string() : lwf::secrets::ResolveSecret(env_name, secrets_path);
#ifdef LWF_HAVE_CURL
        if (!api_key.empty()) {
            CurlHttpClient client;
            return lwf::stt::FetchProviderLanguages(norm, api_key, &client, 5000);
        }
#endif
        return lwf::stt::FetchProviderLanguages(norm, api_key, nullptr);
    });
    model_.SetSleepDaemonFn([]() -> std::pair<bool, std::string> {
        const lwf::cli::trigger::ClientResult res =
            lwf::cli::trigger::Send(lwf::cli::trigger::Command::Sleep, 5000);
        if (res.ok) {
            return {true, "daemon sleeping (models unloaded; press hotkey to wake)"};
        }
        return {false, res.response.empty() ? "daemon not running" : res.response};
    });
    model_.SetQuitDaemonFn([]() -> std::pair<bool, std::string> {
        const lwf::cli::trigger::ClientResult res =
            lwf::cli::trigger::Send(lwf::cli::trigger::Command::Quit, 5000);
        if (res.ok) {
            return {true, "daemon shut down completely"};
        }
        const int pid = lwf::linuxplatform::ReadDaemonPid();
        if (pid > 0 && ::kill(pid, SIGTERM) == 0) {
            return {true, "daemon stopped (SIGTERM)"};
        }
        return {false, res.response.empty() ? "no running daemon found" : res.response};
    });
    model_.SetDaemonLearnAvailable(DaemonLearnBackendReady(config_.Store()));
    model_.SetLearnCommandSender([this] {
        return SendLearnHotkeyCommand(config_.Store().GetBool("hotkey_evdev_enabled"));
    });
    // The daemon's line for the latest learn request; the model decides
    // whether its stamp makes it this capture's.
    model_.SetLearnStatusReader([this] {
        return lwf::linuxplatform::ReadLearnStatus(learn_status_path_);
    });
}

void TuiApp::PumpHotkeyCapture() {
    if (model_.learn_state() != SettingsMenuModel::LearnState::Waiting) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last_capture_poll_ < kCapturePollInterval) {
        return;
    }
    last_capture_poll_ = now;
    // The daemon publishes a learned chord by saving hotkey_ptt (the
    // fallback signal) and its outcome in learn.status; this is the
    // ConfigManager::Reload the `r` key drives, minus the model rebuild
    // (the capture state must survive it). PollHotkeyCapture reads the
    // status line itself.
    config_.Reload();
    model_.PollHotkeyCapture();
}

void TuiApp::DrawFrame() {
    erase();
    editor_cursor_y_ = -1;
    editor_cursor_x_ = -1;
    // P2-9 (FR-17): below the minimum size, one clear message instead of a
    // corrupted layout.
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);
    if (height < kMinRows || width < kMinCols) {
        // R09-5: row 0 for the message, and no key bar below 5 rows - the
        // key bar's status line (height-2) used to overwrite the message on
        // terminals <= 4 rows, leaving a corrupted layout with no hint.
        attron(A_BOLD);
        mvprintw(0, 1, "terminal too small: %dx%d (need %dx%d)", width, height, kMinCols,
                 kMinRows);
        mvprintw(1, 1, "resize the window to continue");
        attroff(A_BOLD);
        if (height >= 5) {
            DrawKeyBar();
        }
        refresh();
        return;
    }
    if (overlay_ != OverlayPage::None) {
        DrawOverlay();
        DrawKeyBar();
        refresh();
        return;
    }
    if (model_.page() == SettingsMenuModel::Page::Editor) {
        DrawEditor();
    } else if (model_.page() == SettingsMenuModel::Page::Picker) {
        // #48 (mic picker): keep the preview capture following the
        // highlighted row ONLY when picking a microphone.
    EnsurePickerMeter();
        DrawPicker();
    } else if (model_.page() == SettingsMenuModel::Page::HotkeyCapture) {
        DrawHotkeyCapture();
    } else if (model_.page() == SettingsMenuModel::Page::ConfirmRestart) {
        DrawConfirmRestart();
    } else {
        DrawGroupsItems();
    }
    DrawKeyBar();
    if (editor_cursor_y_ >= 0 && editor_cursor_x_ >= 0) {
        curs_set(1);
        move(editor_cursor_y_, editor_cursor_x_);
    } else {
        curs_set(0);
    }
    refresh();
}

void TuiApp::DrawGroupsItems() {
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);
    const int main_height = height - kKeyBarHeight - kStatusHeight;

    // TUI-08: header shows unsaved count, dirty key summary, and restart-needed badge.
    std::string header = "Local WisperFlow - Settings";
    if (model_.dirty()) {
        header += " *";
        const std::size_t count = model_.dirty_count();
        if (count > 0) {
            header += " (" + std::to_string(count) + " unsaved";
            const std::string summary = model_.DirtyKeysSummary(3);
            if (!summary.empty()) {
                header += ": " + summary;
            }
            header += ")";
        }
        if (model_.NeedsRestartForDirtyKeys()) {
            header += " [restart needed]";
        }
    }
    attron(A_BOLD);
    mvprintw(0, 1, "%s", SettingsMenuModel::FitEllipsis(header, width - 2).c_str());
    attroff(A_BOLD);

    const auto& groups = model_.group_names();
    const int group_visible = std::max(1, main_height - 3);
    int first = std::max(0, model_.group_cursor() - group_visible + 1);
    for (int i = first; i < static_cast<int>(groups.size()) && i < first + group_visible; ++i) {
        const bool selected = i == model_.group_cursor() && model_.page() == SettingsMenuModel::Page::Groups;
        const bool active_group = i == model_.group_cursor() && model_.page() == SettingsMenuModel::Page::Items;
        if (selected) {
            attron((color_ok_ ? COLOR_PAIR(1) : 0) | A_BOLD);
        } else if (active_group) {
            attron(A_BOLD);
        }
        mvprintw(i - first + 2, 2, "%s %s", (selected || active_group) ? ">" : " ", groups[i].c_str());
        if (selected) {
            attroff((color_ok_ ? COLOR_PAIR(1) : 0) | A_BOLD);
        } else if (active_group) {
            attroff(A_BOLD);
        }
    }

    // W06-2 + TUI-15: items pane with top/bottom scroll indicators and bottom detail line.
    const int item_x = SettingsMenuModel::kItemPaneX;
    const auto& items = model_.item_rows();
    // Rows: 1 = "^ N more" (if scrolled), 2..(main_height - 3) = items,
    //       main_height - 2 = "v N more" (if more below), main_height - 1 = detail/hint line.
    const int visible_rows = std::max(1, main_height - 4);
    int item_first = std::max(0, model_.item_cursor() - visible_rows + 1);
    if (item_first > 0) {
        mvprintw(1, item_x + 2, "^ %d more", item_first);
    }
    for (int i = item_first; i < static_cast<int>(items.size()) && i < item_first + visible_rows;
         ++i) {
        const bool selected = i == model_.item_cursor() &&
                              model_.page() == SettingsMenuModel::Page::Items;
        const int row = i - item_first + 2;
        const std::string composed =
            SettingsMenuModel::ComposeItemRow(items[i], selected, width);
        if (selected) {
            attron((color_ok_ ? COLOR_PAIR(1) : 0) | A_BOLD);
            mvprintw(row, item_x, "%s", composed.c_str());
            attroff((color_ok_ ? COLOR_PAIR(1) : 0) | A_BOLD);
        } else if (color_ok_) {
            // TUI-04: colorize trailing status markers ([applies now] green,
            // [restart] magenta, [!] red) while preserving exact ComposeItemRow layout.
            std::size_t badge_pos = std::string::npos;
            int badge_pair = 0;
            if (const auto pos = composed.rfind("[!]"); pos != std::string::npos) {
                badge_pos = pos;
                badge_pair = 5;
            } else if (const auto pos2 = composed.rfind("[applies now]"); pos2 != std::string::npos) {
                badge_pos = pos2;
                badge_pair = 3;
            } else if (const auto pos3 = composed.rfind("[restart]"); pos3 != std::string::npos) {
                badge_pos = pos3;
                badge_pair = 4;
            }
            if (badge_pos != std::string::npos && badge_pair != 0) {
                const std::string prefix = composed.substr(0, badge_pos);
                const std::string badge = composed.substr(badge_pos);
                mvprintw(row, item_x, "%s", prefix.c_str());
                attron(COLOR_PAIR(badge_pair));
                printw("%s", badge.c_str());
                attroff(COLOR_PAIR(badge_pair));
            } else {
                mvprintw(row, item_x, "%s", composed.c_str());
            }
        } else {
            mvprintw(row, item_x, "%s", composed.c_str());
        }
    }
    const int remaining_below = static_cast<int>(items.size()) - (item_first + visible_rows);
    if (remaining_below > 0) {
        mvprintw(main_height - 2, item_x + 2, "v %d more", remaining_below);
    }

    // TUI-08: bottom detail / hint line (conflict warning, keysym hint, or full untruncated value).
    if (model_.page() == SettingsMenuModel::Page::Items && model_.item_cursor() >= 0 &&
        model_.item_cursor() < static_cast<int>(items.size())) {
        const auto& sel = items[static_cast<std::size_t>(model_.item_cursor())];
        std::string hint;
        bool is_conflict = false;
        if (sel.has_conflict) {
            hint = "CONFLICT: " + sel.conflict_note;
            is_conflict = true;
        } else {
            hint = model_.KeysymHint();
            if (hint.empty()) {
                hint = model_.CurrentItemHint();
            }
        }
        if (!hint.empty()) {
            const int hint_row = std::max(2, main_height - 1);
            if (is_conflict && color_ok_) {
                attron(COLOR_PAIR(5) | A_BOLD);
            }
            mvprintw(hint_row, item_x, "%s",
                     SettingsMenuModel::FitEllipsis(hint, width - item_x - 1).c_str());
            if (is_conflict && color_ok_) {
                attroff(COLOR_PAIR(5) | A_BOLD);
            }
        }
    }
}

void TuiApp::DrawEditor() {
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);
    attron(A_BOLD);
    mvprintw(2, 2, "Edit value");
    attroff(A_BOLD);
    const auto& items = model_.item_rows();
    std::string label;
    if (model_.editor_masked()) {
        label = model_.editor_key();
    } else if (model_.item_cursor() >= 0 && model_.item_cursor() < static_cast<int>(items.size()) &&
               items[model_.item_cursor()].key == model_.editor_key()) {
        label = items[model_.item_cursor()].label;
    } else if (!model_.editor_key().empty()) {
        label = model_.editor_key();
    } else if (model_.item_cursor() >= 0 && model_.item_cursor() < static_cast<int>(items.size())) {
        label = items[model_.item_cursor()].label;
    }
    mvprintw(4, 2, "Key:    %s",
             SettingsMenuModel::FitEllipsis(label, width - 11).c_str());
    // W06-4: the draft is drawn capped to the editor width - uncapped, a
    // long value wrapped over the hint line and smeared down the pane.
    // The FULL value stays in the model; only the display is fitted, with
    // a tail ellipsis so the end being typed stays visible.
    const int draft_cols = width - 2 /*margin*/ - 8 /*"Value:  "*/ - 1 /*cursor cell*/;
    if (draft_cols > 0) {
        const std::string display_draft =
            model_.editor_masked() ? std::string(model_.editor_draft().size(), '*')
                                   : model_.editor_draft();
        const int cursor_col = model_.editor_masked()
                                   ? static_cast<int>(std::min(model_.editor_cursor(), display_draft.size()))
                                   : Utf8Cols(display_draft, model_.editor_cursor());
        const int total_cols = model_.editor_masked()
                                   ? static_cast<int>(display_draft.size())
                                   : Utf8Cols(display_draft, display_draft.size());
        int scroll_col = 0;
        if (cursor_col >= draft_cols) {
            scroll_col = cursor_col - draft_cols + 1;
        }
        const std::size_t start_byte = model_.editor_masked()
                                           ? static_cast<std::size_t>(scroll_col)
                                           : Utf8AdvanceCols(display_draft, 0, scroll_col);
        const std::size_t end_byte = model_.editor_masked()
                                         ? std::min(display_draft.size(), start_byte + static_cast<std::size_t>(draft_cols))
                                         : Utf8AdvanceCols(display_draft, start_byte, draft_cols);
        const std::string visible_slice = display_draft.substr(start_byte, end_byte - start_byte);
        mvprintw(5, 2, "Value:  %s", visible_slice.c_str());
        (void)total_cols;
        editor_cursor_y_ = 5;
        editor_cursor_x_ = 10 + (cursor_col - scroll_col);
    }
    if (!model_.editor_error().empty()) {
        if (color_ok_) {
            attron(COLOR_PAIR(5) | A_BOLD);
        }
        mvprintw(6, 2, "Error:  %s",
                 SettingsMenuModel::FitEllipsis(model_.editor_error(), width - 11).c_str());
        if (color_ok_) {
            attroff(COLOR_PAIR(5) | A_BOLD);
        }
    }
    const std::string editor_hint =
        model_.editor_masked()
            ? "Enter saves to secrets.env (0600), empty Enter clears, Esc cancels"
            : "Enter commits, Esc cancels | Left/Right/Home/End move, Ctrl+U/W/K edit";
    mvprintw(8, 2, "%s", SettingsMenuModel::FitEllipsis(editor_hint, width - 3).c_str());
    // D-1: the editor layout is fixed rows - height is intentionally
    // unused (same suppression as the other panes).
    (void)height;
}

// --- #48 (mic picker) -------------------------------------------------------

void TuiApp::RefreshCaptureDevices() {
    // The shared enumeration seam (src/audio/CaptureDevices.cpp): FULL
    // builds list the capture devices, light builds return {} - and the
    // model then keeps mic_device on the free-text editor (the honest
    // degrade, no picker rows to select from).
    auto devices = lwf::audio::EnumerateCaptureDevices();
    if (devices.empty()) {
        devices = lwf::linuxaudio::EnumerateLinuxCaptureDevices();
    }
    model_.SetCaptureDevices(devices);
}

void TuiApp::RefreshHotkeyCapture() {
    model_.SetHotkeyCaptureAvailable(lwf::linuxhotkey::CanCaptureChord());
}

void TuiApp::EnsurePickerMeter() {
#ifdef LWF_BUILD_FULL
    if (model_.page() != SettingsMenuModel::Page::Picker ||
        model_.picker_kind() != SettingsMenuModel::PickerKind::MicDevice) {
        if (picker_preview_ != nullptr) {
            // Leaving the picker: stop the preview and release its capture
            // (MicPreview's dtor stops a running one).
            picker_preview_.reset();
            preview_device_.clear();
            meter_error_.clear();
        }
        return;
    }
    const std::string target = model_.PickerSelectedValue();
    if (picker_preview_ != nullptr && preview_device_ == target) {
        return;  // the running preview already targets the highlighted row
    }
    // Re-target: tear the old preview down first (MicPreview owns its
    // capture, and the new device's MiniaudioCapture is constructed while
    // the old capture is fully stopped - the same between-sessions contract
    // the engine's switch path honors).
    picker_preview_.reset();
    preview_device_ = target;
    meter_error_.clear();
    try {
        auto capture = std::make_unique<MiniaudioCapture>(kMeterSampleRate, 1, target);
        picker_preview_ = std::make_unique<MicPreview>(std::move(capture), target);
        picker_preview_->Start();
    } catch (const std::exception& e) {
        // The meter stays off with the reason on the pane; the picker itself
        // remains fully usable (selection commits without a meter). A device
        // that cannot even be previewed is exactly what the level bar would
        // have said - nothing - so saying why beats a dead bar.
        meter_error_ = e.what();
        lwf::Log::Warning(std::string("mic preview meter unavailable: ") + e.what());
    }
#else
    // Light build: no capture implementation exists to drive a meter - the
    // pane draws the honest "no live meter in this build" line (and the
    // picker never opens here anyway: enumeration is empty, so mic_device
    // stays on the free-text editor).
#endif
}

void TuiApp::DrawPicker() {
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);

    const auto kind = model_.picker_kind();
    const bool is_mic = (kind == SettingsMenuModel::PickerKind::MicDevice);
    std::string title = "Pick microphone";
    if (kind == SettingsMenuModel::PickerKind::SttProvider) {
        title = "Pick STT provider";
    } else if (kind == SettingsMenuModel::PickerKind::HotkeyPreset) {
        title = "Pick hotkey preset (" + model_.picker_key() + ")";
    } else if (kind == SettingsMenuModel::PickerKind::ApiKey) {
        title = "API Keys (stored in secrets.env 0600; config.json untouched)";
    } else if (kind == SettingsMenuModel::PickerKind::CleanupPrompt) {
        title = "Cleanup LLM Prompts / Modes (applies live via SIGHUP)";
    } else if (kind == SettingsMenuModel::PickerKind::Language) {
        title = "Pick language — " + lwf::stt::ProviderDisplayName(model_.language_picker_provider()) +
                " (" + model_.picker_key() + ")";
    }

    attron(A_BOLD);
    mvprintw(1, 2, "%s", SettingsMenuModel::FitEllipsis(title, width - 4).c_str());
    attroff(A_BOLD);

    const auto& rows = model_.picker_rows();
    const auto& visible_indices = model_.picker_visible_indices();

    // TUI-07: live filter bar & match counter.
    std::string filter_line;
    if (picker_filter_active_ || !model_.picker_filter().empty()) {
        filter_line = "Filter: /" + model_.picker_filter() +
                      (picker_filter_active_ ? "_" : "") +
                      "  (" + std::to_string(visible_indices.size()) + "/" +
                      std::to_string(rows.size()) + " matches)";
    } else {
        filter_line = std::to_string(rows.size()) + " options (press / to filter)";
    }
    if (picker_filter_active_ && color_ok_) {
        attron(COLOR_PAIR(2) | A_BOLD);
    }
    mvprintw(2, 2, "%s", SettingsMenuModel::FitEllipsis(filter_line, width - 4).c_str());
    if (picker_filter_active_ && color_ok_) {
        attroff(COLOR_PAIR(2) | A_BOLD);
    }

    // The list window: rows 4..(height - 8), reserving row 3 for "^ N more"
    // and row (height - 7) for "v N more" (TUI-15/TUI-17).
    const int list_top = 4;
    const int list_bottom = std::max(list_top, height - 8);
    const int visible = std::max(1, list_bottom - list_top + 1);
    int cursor_pos = 0;
    for (int p = 0; p < static_cast<int>(visible_indices.size()); ++p) {
        if (visible_indices[static_cast<std::size_t>(p)] == model_.picker_cursor()) {
            cursor_pos = p;
            break;
        }
    }
    int first = std::max(0, cursor_pos - visible + 1);
    if (first > 0) {
        mvprintw(3, 4, "^ %d more", first);
    }
    if (visible_indices.empty()) {
        mvprintw(list_top, 4, "(no matches - press Backspace or Esc to clear filter)");
    }
    for (int p = first; p < static_cast<int>(visible_indices.size()) && p < first + visible; ++p) {
        const int idx = visible_indices[static_cast<std::size_t>(p)];
        const bool selected = idx == model_.picker_cursor();
        std::string label = (is_mic && idx == 0)
                                ? rows[static_cast<std::size_t>(idx)].label + " (mic_device unset)"
                                : rows[static_cast<std::size_t>(idx)].label;
        const bool is_cur = rows[static_cast<std::size_t>(idx)].is_current;
        std::string line = std::string(selected ? "> " : "  ") + label +
                           (is_cur ? " [current]" : "");
        const std::string fitted = SettingsMenuModel::FitEllipsis(line, width - 3);
        const int draw_row = p - first + list_top;
        if (selected) {
            attron((color_ok_ ? COLOR_PAIR(1) : 0) | A_BOLD);
            mvprintw(draw_row, 2, "%s", fitted.c_str());
            attroff((color_ok_ ? COLOR_PAIR(1) : 0) | A_BOLD);
        } else if (is_cur && color_ok_) {
            const auto pos = fitted.rfind("[current]");
            if (pos != std::string::npos) {
                mvprintw(draw_row, 2, "%s", fitted.substr(0, pos).c_str());
                attron(COLOR_PAIR(3));
                printw("%s", fitted.substr(pos).c_str());
                attroff(COLOR_PAIR(3));
            } else {
                mvprintw(draw_row, 2, "%s", fitted.c_str());
            }
        } else {
            mvprintw(draw_row, 2, "%s", fitted.c_str());
        }
    }
    const int more_below = static_cast<int>(visible_indices.size()) - (first + visible);
    if (more_below > 0) {
        mvprintw(list_bottom + 1, 4, "v %d more", more_below);
    }

    if (is_mic) {
        // The live level meter (FULL builds) + the too-quiet / clipping hints,
        // on the row the highlighted selection would write.
        const int meter_row = height - 6;
        const int hint_row = height - 5;
#ifdef LWF_BUILD_FULL
        if (picker_preview_ != nullptr) {
            const float level = picker_preview_->Level();
            const int filled = std::clamp(
                static_cast<int>(std::lround(level * static_cast<float>(kMeterColumns))), 0,
                kMeterColumns);
            std::string bar = "[";
            bar.append(static_cast<std::size_t>(filled), '#');
            bar.append(static_cast<std::size_t>(kMeterColumns - filled), ' ');
            bar += "]";
            const int percent = static_cast<int>(std::lround(level * 100.0f));
            mvprintw(meter_row, 2, "Level %s %3d%%", bar.c_str(), percent);
            // Hints computed from the current level - the capture's level is
            // peak-decayed, so a transient does not flash a hint for one tick.
            if (level >= kClippingLevel) {
                if (color_ok_) {
                    attron(COLOR_PAIR(5) | A_BOLD);
                }
                mvprintw(hint_row, 2, "clipping - lower the input gain or move away");
                if (color_ok_) {
                    attroff(COLOR_PAIR(5) | A_BOLD);
                }
            } else if (level > 0.0f && level < kTooQuietLevel) {
                mvprintw(hint_row, 2, "too quiet - raise the input gain, check the device");
            } else {
                mvprintw(hint_row, 2, "speak into the microphone to check the level");
            }
        } else if (!meter_error_.empty()) {
            mvprintw(meter_row, 2, "Level (unavailable)");
            mvprintw(hint_row, 2, "%s",
                     SettingsMenuModel::FitEllipsis(meter_error_, width - 3).c_str());
        } else {
            mvprintw(meter_row, 2, "Level (no live meter in this build)");
            mvprintw(hint_row, 2, "selection works without a meter");
        }
#else
        mvprintw(meter_row, 2, "Level (no live meter in this build)");
        mvprintw(hint_row, 2, "selection works without a meter");
#endif
        mvprintw(height - 4, 2, "Enter: select  r: refresh devices  t: type name  Esc: cancel");
    } else if (kind == SettingsMenuModel::PickerKind::SttProvider) {
        mvprintw(height - 5, 2, "Press K to set cloud API keys in secrets.env (never saved to config.json).");
        mvprintw(height - 4, 2, "Enter selects, Esc cancels - save & restart daemon (F5) to apply");
    } else if (kind == SettingsMenuModel::PickerKind::CleanupPrompt) {
        mvprintw(height - 5, 2, "Active prompt steers the cleanup LLM on every dictation (Wayland & X11).");
        mvprintw(height - 4, 2, "Enter: activate/add  e: edit custom  x: delete custom  Esc: back");
    } else if (kind == SettingsMenuModel::PickerKind::Language) {
        mvprintw(height - 5, 2, "%s",
                 SettingsMenuModel::FitEllipsis(model_.language_picker_note(), width - 3).c_str());
        mvprintw(height - 4, 2, "Enter: select  r: refresh from API  t: custom code  Esc: cancel");
    } else {
        mvprintw(height - 4, 2, "Enter selects, Esc cancels - save (F2) to apply");
    }
    curs_set(0);
}

void TuiApp::DrawHotkeyCapture() {
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);

    attron(A_BOLD);
    mvprintw(2, 2, "Capture hotkey");
    attroff(A_BOLD);

    const std::string key_label = model_.capture_key();
    const std::string current = config_.Store().GetString(key_label);
    mvprintw(4, 2, "Setting: %s", SettingsMenuModel::FitEllipsis(key_label, width - 12).c_str());
    mvprintw(5, 2, "Current: %s",
             SettingsMenuModel::FitEllipsis(current.empty() ? "(unset)" : current, width - 12)
                 .c_str());

    int row = 7;
    if (!model_.capture_has_result()) {
        mvprintw(row++, 2, "Press Enter to capture the next chord.");
        mvprintw(row++, 2, "Press 'p' for presets, 't' to type, 'c' to clear, 'd' for default.");
        mvprintw(row++, 2, "Press Esc to cancel without changing this setting.");
        mvprintw(row++, 2,
                 "Note: if the daemon holds the grab, use 'p', 't', or the Capture Hotkey row.");
    } else if (!model_.capture_error().empty()) {
        mvprintw(row++, 2, "Validation failed: %s",
                 SettingsMenuModel::FitEllipsis(model_.capture_error(), width - 22).c_str());
        mvprintw(row++, 2, "Enter retries, 'p' presets, 't' type, 'c' clear, 'd' default, Esc cancels.");
    } else {
        mvprintw(row++, 2, "Captured: %s",
                 SettingsMenuModel::FitEllipsis(model_.capture_chord(), width - 13).c_str());
        const auto& warnings = model_.capture_warnings();
        if (warnings.empty()) {
            mvprintw(row++, 2, "Conflict check: OK (no conflicts detected)");
        } else {
            for (const auto& warning : warnings) {
                if (row >= height - 5) {
                    break;
                }
                mvprintw(row++, 2, "%s",
                         SettingsMenuModel::FitEllipsis("WARNING: " + warning.message, width - 3)
                             .c_str());
            }
        }
        mvprintw(height - 4, 2,
                 "Enter applies, 'p' presets, 't' type, 'c' clear, 'd' default, Esc cancels");
    }
    curs_set(0);
}

void TuiApp::DrawConfirmRestart() {
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);
    attron(A_BOLD);
    mvprintw(2, 2, "Restart daemon?");
    attroff(A_BOLD);
    mvprintw(4, 2, "You have unsaved settings changes.");
    mvprintw(6, 2, "  s   Save changes and restart daemon");
    mvprintw(7, 2, "  d   Discard unsaved changes and restart daemon");
    mvprintw(8, 2, "  Esc Cancel (stay in settings, keep unsaved edits)");
    curs_set(0);
    (void)width;
    (void)height;
}

void TuiApp::DrawOverlay() {
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);

    attron(A_BOLD);
    if (overlay_ == OverlayPage::Log) {
        const int visible = std::max(1, height - 4);
        const int total = static_cast<int>(log_lines_.size());
        const int max_scroll = std::max(0, total - visible);
        const int start = log_follow_tail_ ? max_scroll : std::clamp(log_scroll_offset_, 0, max_scroll);
        const int end = std::min(total, start + visible);
        std::string title = "Log viewer";
        if (total > 0) {
            title += " (" + std::to_string(start + 1) + "-" + std::to_string(end) + "/" +
                     std::to_string(total) + ")";
        }
        title += " - " + log_path_;
        mvprintw(0, 1, "%s", SettingsMenuModel::FitEllipsis(title, width - 2).c_str());
        attroff(A_BOLD);
        int row = 2;
        for (int i = start; i < end && row < height - 2; ++i, ++row) {
            mvprintw(row, 1, "%s",
                     SettingsMenuModel::FitEllipsis(log_lines_[static_cast<std::size_t>(i)], width - 2)
                         .c_str());
        }
    } else if (overlay_ == OverlayPage::Status) {
        mvprintw(0, 1, "Status");
        attroff(A_BOLD);
        const auto caps = lwf::linuxplatform::ProbeCapabilities();
        const int pid = lwf::linuxplatform::ReadDaemonPid();
        const std::string session = lwf::linuxplatform::ToString(lwf::linuxplatform::DetectSession());
        int row = 2;
        mvprintw(row++, 2, "Daemon:      %s",
                 pid > 0 ? ("running (pid " + std::to_string(pid) + ")").c_str() : "not running");
        mvprintw(row++, 2, "Session:     %s", session.c_str());
        mvprintw(row++, 2, "Hotkey X11:  %s", caps.x11_hotkey ? "available" : "no");
        mvprintw(row++, 2, "Hotkey evdev:%s", caps.evdev_hotkey ? "readable" : "no");
        mvprintw(row++, 2, "XTest inject:%s", caps.xtest_inject ? "built" : "no");
        mvprintw(row++, 2, "Toasts:      %s", caps.toasts ? "notify-send" : "missing");
        // Issue #54: which engine handled the last dictation - the same
        // persisted record the CLI `status` screen reads (redacted: engine
        // name, fallback category, gate reason - never a key or transcript).
        {
            std::string engine_row = "(no dictation yet)";
            if (last_engine_.has_value()) {
                const std::string summary = EngineStatusSummary(*last_engine_);
                if (!summary.empty()) {
                    engine_row = summary;
                }
            }
            mvprintw(row++, 2, "STT engine:  %s", engine_row.c_str());
        }
        mvprintw(row++, 2, "Unsaved:     %s", model_.dirty() ? "yes (F2 saves)" : "no");
    } else {
        const auto& lines = HelpLines();
        const int visible = std::max(1, height - 4);
        const int total = static_cast<int>(lines.size());
        const int max_scroll = std::max(0, total - visible);
        const int start = std::clamp(help_scroll_offset_, 0, max_scroll);
        const int end = std::min(total, start + visible);
        std::string title = "Help";
        if (max_scroll > 0) {
            title += " (" + std::to_string(start + 1) + "-" + std::to_string(end) + "/" +
                     std::to_string(total) + " - Up/Down to scroll)";
        }
        mvprintw(0, 1, "%s", SettingsMenuModel::FitEllipsis(title, width - 2).c_str());
        attroff(A_BOLD);
        int row = 2;
        for (int i = start; i < end && row < height - 2; ++i, ++row) {
            mvprintw(row, 2, "%s",
                     SettingsMenuModel::FitEllipsis(lines[static_cast<std::size_t>(i)], width - 3)
                         .c_str());
        }
    }
}

void TuiApp::DrawKeyBar() {
    int width = 0;
    int height = 0;
    getmaxyx(stdscr, height, width);
    const int status_row = height - kKeyBarHeight - kStatusHeight;
    const std::string& model_status = model_.status();
    // Issue #81: a capture's state outranks the flash and the model status.
    const std::string learn_status = model_.LearnStatusLine();
    std::string status = !learn_status.empty()
                             ? learn_status
                             : (!status_flash_.empty() ? status_flash_ : model_status);
    if (status.empty()) {
        status = model_.page() == SettingsMenuModel::Page::Groups ? "Pick a group" : "Pick a value";
    }
    if (color_ok_) {
        attron(COLOR_PAIR(2));
    }
    // W06-8: fit the real terminal width with an explicit ellipsis (was:
    // "%.100s" - at 80 columns the E-15 restart-key list was silently cut
    // mid-key with no hint that anything was missing). The full message
    // stays in the model.
    mvprintw(status_row, 1, "%s", SettingsMenuModel::FitEllipsis(status, width - 1).c_str());
    if (color_ok_) {
        attroff(COLOR_PAIR(2));
    }
    // The flash is consumed by the input loop on the next REAL key, not
    // here: with W06-7's poll ticks this runs ~20x/s and clearing here
    // would flash messages for a single 50ms tick instead of until the
    // next keypress.

    attron(A_REVERSE);
    const char* bar = nullptr;
    if (overlay_ == OverlayPage::Log) {
        bar = " Up/Down/PgUp/PgDn:Scroll  L:Refresh  q/Esc:Close  F10:Quit";
    } else if (overlay_ == OverlayPage::Help) {
        bar = " Up/Down/PgUp/PgDn:Scroll  Home/End:Jump  q/Esc:Close  F10:Quit";
    } else if (overlay_ == OverlayPage::Status) {
        bar = " q/Esc:Close  F10:Quit";
    } else if (model_.page() == SettingsMenuModel::Page::ConfirmRestart) {
        bar = " s:Save & Restart  d:Discard & Restart  Esc:Cancel";
    } else if (model_.page() == SettingsMenuModel::Page::Editor) {
        bar = " Enter:Commit  Left/Right:Move  Ctrl+U:Clear  Esc:Cancel  F2:Save";
    } else if (model_.page() == SettingsMenuModel::Page::Picker) {
        if (picker_filter_active_) {
            bar = " Type to filter  Bksp:Del  Enter:Done  Esc:Clear filter";
        } else if (model_.picker_kind() == SettingsMenuModel::PickerKind::MicDevice) {
            bar = " Enter:Select  /:Filter  r:Refresh  t:Type  Esc:Cancel  F2:Save";
        } else if (model_.picker_kind() == SettingsMenuModel::PickerKind::CleanupPrompt) {
            bar = " Enter:Activate/Add  /:Filter  e:Edit  x:Delete  Esc:Back";
        } else if (model_.picker_kind() == SettingsMenuModel::PickerKind::Language) {
            bar = " Enter:Select  /:Filter  r:Refresh  t:Custom  Esc:Cancel";
        } else {
            bar = " Enter:Select  /:Filter  Esc:Cancel  F2:Save  F5:Restart";
        }
    } else if (model_.page() == SettingsMenuModel::Page::HotkeyCapture) {
        bar = " Enter:Capture/Apply  p:Presets  t:Type  c:Clear  d:Default  Esc:Cancel";
    } else if (width >= 100) {
        bar = " Enter:Edit  Tab:Pane  P:Prompts  K:Keys  m:Mic  g:Lang  F2:Save  F5:Restart  ?:Help  q:Quit";
    } else {
        bar = " Enter:Edit  Tab:Pane  F2:Save  F5:Restart  L:Log  ?:Help  q:Quit";
    }
    mvprintw(height - 1, 0, "%s",
             SettingsMenuModel::FitEllipsis(bar, width).c_str());
    clrtoeol();
    attroff(A_REVERSE);
}
