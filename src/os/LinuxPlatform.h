#pragma once

// Platform glue for the Linux port (plan 2026-11-21, changes C02-C07).
//
// Session/backend detection, adapter factories with compile-time capability
// probing (X11, XTest, ncurses are optional at build time and degrade at
// runtime), and the daemon control surface the TUI uses (pid file, SIGHUP
// reload). Everything here is Linux-only; Windows sources never see it.

#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/SettingsStore.h"
#include "os/LinuxHotkeyPortalModel.h"

#include <memory>
#include <string>
#include <vector>

class IHotkeyListener;
class ITextInjector;
class LinuxNotifier;
class LinuxTextInjector;

namespace lwf::linuxplatform {

enum class Session { X11, Wayland, Headless };

// Linux appends " (deleted)" to /proc/<pid>/exe when the executable
// inode has been replaced during an upgrade. Strip that exact trailing
// marker before comparing the basename; do not weaken process-name matching.
inline std::string NormalizeProcExeBasename(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    constexpr char kDeletedSuffix[] = " (deleted)";
    constexpr std::size_t kDeletedSuffixLength = sizeof(kDeletedSuffix) - 1;
    if (name.size() >= kDeletedSuffixLength &&
        name.compare(name.size() - kDeletedSuffixLength, kDeletedSuffixLength,
                     kDeletedSuffix) == 0) {
        name.erase(name.size() - kDeletedSuffixLength);
    }
    return name;
}

Session DetectSession();

// Inline since P2-3: doctor's pure diagnosis layer renders it, and that
// layer must not link the whole platform TU (X11 chain) for a two-word
// label.
inline const char* ToString(Session session) {
    switch (session) {
        case Session::X11:
            return "x11";
        case Session::Wayland:
            return "wayland";
        case Session::Headless:
            return "headless";
    }
    return "unknown";
}

// Capability report for logs, the TUI status page and tests.
struct Capabilities {
    bool x11_hotkey = false;   // built with X11 and a display is reachable
    bool evdev_hotkey = false; // /dev/input readable (input group)
    bool xtest_inject = false; // built with Xtst
    bool tui = false;          // built with ncurses
    bool toasts = false;       // notify-send on PATH
    // Issue #83: the GlobalShortcuts portal probe on a Wayland session
    // (Supported / Unsupported / Unavailable); NotProbed on every other
    // session and in a build without libdbus-1 (Unavailable there).
    PortalProbeResult portal_hotkey = PortalProbeResult::NotProbed;
};
Capabilities ProbeCapabilities();

// The portal probe for `session` (NotProbed outside Wayland). On Wayland it
// opens a private bus connection for one bounded Introspect round trip.
PortalProbeResult ProbePortalForSession(Session session);

// The `wayland_hotkey_backend` config value: Auto when unset, and Auto with
// one Warning when the value is not one of auto|portal|off.
WaylandHotkeyBackend WaylandHotkeyBackendFromSettings(const SettingsStore& settings);

// Chooses and constructs the hotkey listener for this session and config:
// X11 grab first, evdev when Wayland + opted in. Returns nullptr (with a
// logged reason) when no backend can run; the daemon stays up without a
// hotkey instead of dying.
std::unique_ptr<IHotkeyListener> CreateHotkeyListener(const SettingsStore& settings);

// The injector, always available (clipboard path needs no build flags).
std::unique_ptr<LinuxTextInjector> CreateTextInjector();

// Daemon control used by the TUI: the flock'd lock file under
// XDG_RUNTIME_DIR (or the per-user lwf data dir, never /tmp) carries the
// daemon pid; SIGHUP is the reload handshake.
std::string DaemonLockFile();
// 0 when no daemon is running. The pid must still identify as the daemon
// binary (/proc/<pid>/exe basename, comm fallback - R12-1/R12-4): a live but
// unrelated process holding a recycled pid reads as 0, so status/doctor
// never report a phantom daemon and the TUI never SIGHUPs a stranger.
int ReadDaemonPid();
bool IsProcessAlive(int pid);     // false for 0/negative/dead pids (liveness only, no identity)
// SIGHUP; false when it failed or the pid no longer identifies as the
// daemon (re-verified at signal time).
bool SendReloadToDaemon(int pid);

// Loads bindings exactly like the Windows path, plus the Linux-only
// hotkey_keysym single-key binding (plan C09).
std::vector<Binding> LoadBindingsLinux(const SettingsStore& settings);

}  // namespace lwf::linuxplatform
