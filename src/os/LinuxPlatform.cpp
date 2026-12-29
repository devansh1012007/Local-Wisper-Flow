#include "os/LinuxPlatform.h"

#include "core/Log.h"
#include "os/LinuxHotkeyEvdev.h"
#include "os/LinuxHotkeyListener.h"
#include "os/LinuxNotifier.h"
#include "os/LinuxTextInjector.h"
#include "os/SingleInstance.h"

#ifdef LWF_HAVE_DBUS
#include "os/LinuxDbus.h"
#include "os/LinuxHotkeyPortal.h"
#endif

#include <sys/types.h>

#include <csignal>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unistd.h>

namespace lwf::linuxplatform {
namespace {

// R10-2: hotkey start-up errors are toasted through a process-lifetime
// notifier. The old code constructed a temporary LinuxNotifier on the error
// path; its destructor joined the worker before it could take an item off
// the queue, so the toast - and with it the user-facing reason the daemon
// runs without a global hotkey - was silently discarded. A function-local
// static keeps the worker alive for the whole process: the daemon stays up
// long after these rare start-up errors, so the queued toast is delivered
// within milliseconds, and the destructor joins the worker at process exit
// (bounded by one in-flight 5 s notify-send). LinuxNotifier::WaitUntilIdleFor
// exists for callers that must observe delivery; the start-up path must not
// block on a toast, so it relies on the shared lifetime instead.
LinuxNotifier& SharedNotifier() {
    static LinuxNotifier notifier;
    return notifier;
}

bool X11BuildEnabled() {
#if defined(LWF_HAVE_X11)
    return true;
#else
    return false;
#endif
}

bool XtstBuildEnabled() {
#if defined(LWF_HAVE_XTST)
    return true;
#else
    return false;
#endif
}

bool TuiBuildEnabled() {
#if defined(LWF_HAVE_CURSES)
    return true;
#else
    return false;
#endif
}

// R12-1/R12-4: daemon identity for pid-file trust. kill(pid, 0) only proves
// that SOME process holds the pid; after a daemon crash the pid can be
// recycled by an unrelated process, and SIGHUP's default action would
// TERMINATE it (TUI save) while status/doctor reported a phantom daemon.
// The identity anchor is the shipped daemon binary name (CMakeLists keeps
// the Linux OUTPUT_NAME local-wisper-flow; the installed unit runs
// /usr/lib/local-wisper-flow/local-wisper-flow).
constexpr const char* kDaemonBinaryName = "local-wisper-flow";
// /proc/<pid>/comm is capped at TASK_COMM_LEN-1 = 15 characters by the
// kernel, so "local-wisper-flow" (17) surfaces as "local-wisper-fl".
constexpr std::size_t kCommLengthLimit = 15;

// Reads a /proc/<pid>/<leaf> symlink target ("" when unreadable).
std::string ReadProcSymlink(int pid, const char* leaf) {
    char buffer[4096];
    const std::string link = "/proc/" + std::to_string(pid) + "/" + leaf;
    const ssize_t length = ::readlink(link.c_str(), buffer, sizeof(buffer) - 1);
    if (length <= 0) {
        return std::string();
    }
    buffer[length] = '\0';
    return std::string(buffer);
}

std::string ReadProcComm(int pid) {
    std::ifstream file("/proc/" + std::to_string(pid) + "/comm");
    std::string comm;
    std::getline(file, comm);
    return comm;
}

// True when the pid's /proc/<pid>/stat state field is 'Z': the process is
// dead and only its parent's reap is pending. A zombie has no /exe, so the
// comm fallback below would otherwise keep matching the dead daemon.
bool IsZombiePid(int pid) {
    std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(file, line)) {
        return false;
    }
    // comm (field 2) may contain spaces/parens; the state is the first
    // character after the LAST ')'.
    const std::size_t close_paren = line.rfind(')');
    return close_paren != std::string::npos && close_paren + 2 < line.size() &&
           line[close_paren + 2] == 'Z';
}

// The binary name OUR daemon runs as: the TUI/status/doctor run in the same
// binary as the daemon, so our own /proc/self/exe basename is the strongest
// expectation; the hardcoded shipped name covers cross-binary launches
// (TUI from a build tree, daemon from /usr/lib).
const std::string& DaemonProcessName() {
    static const std::string name = [] {
        const std::string self_exe = ReadProcSymlink(::getpid(), "exe");
        return self_exe.empty() ? std::string(kDaemonBinaryName) : NormalizeProcExeBasename(self_exe);
    }();
    return name;
}

// True when an observed name matches the daemon binary. comm_truncated:
// /proc/<pid>/comm is capped at 15 chars, so expected names are compared
// truncated there.
bool MatchesDaemonName(const std::string& observed, bool comm_truncated) {
    if (observed.empty()) {
        return false;
    }
    const std::string candidates[2] = {DaemonProcessName(), std::string(kDaemonBinaryName)};
    for (const std::string& candidate : candidates) {
        std::string name = candidate;
        if (comm_truncated && name.size() > kCommLengthLimit) {
            name.resize(kCommLengthLimit);
        }
        if (observed == name) {
            return true;
        }
    }
    return false;
}

// True when the pid identifies as OUR daemon: /proc/<pid>/exe basename is
// the primary check (readable for same-uid processes; unreadable means
// another user's process or a kernel thread), with /proc/<pid>/comm as the
// fallback. An unverified pid is never treated as the daemon.
bool IsDaemonProcess(int pid) {
    if (pid <= 0 || IsZombiePid(pid)) {
        return false;
    }
    const std::string exe = ReadProcSymlink(pid, "exe");
    if (!exe.empty()) {
        return MatchesDaemonName(NormalizeProcExeBasename(exe), false);
    }
    const std::string comm = ReadProcComm(pid);
    return !comm.empty() && MatchesDaemonName(comm, true);
}

}  // namespace

Session DetectSession() {
    if (std::getenv("WAYLAND_DISPLAY") != nullptr) {
        return Session::Wayland;
    }
    if (std::getenv("DISPLAY") != nullptr) {
        return Session::X11;
    }
    return Session::Headless;
}

Capabilities ProbeCapabilities() {
    Capabilities caps;
    caps.x11_hotkey = X11BuildEnabled() && LinuxHotkeyListener::DisplayAvailable();
    caps.evdev_hotkey = LinuxHotkeyEvdev::DevicesAvailable();
    caps.xtest_inject = XtstBuildEnabled();
    caps.tui = TuiBuildEnabled();
    caps.toasts = SharedNotifier().Available();
    caps.portal_hotkey = ProbePortalForSession(DetectSession());
    return caps;
}

PortalProbeResult ProbePortalForSession(Session session) {
    if (session != Session::Wayland) {
        return PortalProbeResult::NotProbed;
    }
#ifdef LWF_HAVE_DBUS
    lwf::dbus::SessionBus bus;
    if (!bus.Connect()) {
        return PortalProbeResult::Unavailable;
    }
    return ProbeGlobalShortcutsPortal(bus);
#else
    return PortalProbeResult::Unavailable;
#endif
}


std::unique_ptr<IHotkeyListener> CreateHotkeyListener(const SettingsStore& settings) {
    HotkeyTracker::Options options;
    options.avoid_altgr_conflict = settings.GetBool("avoid_altgr_conflict");
    options.double_tap_window_ms = settings.GetInt("double_tap_window_ms");
    options.stuck_key_guard_ms = HotkeyTracker::StuckKeyGuardMsForRecording(
        settings.GetInt("max_recording_ms"));
    std::vector<Binding> bindings = LoadBindingsLinux(settings);

    const Session session = DetectSession();
    const bool evdev_enabled = settings.GetBool("hotkey_evdev_enabled");
    // Issue #83: one selection for the factory, doctor and status - the plan
    // is a pure function of the session, the portal probe, the configured
    // Wayland backend and the evdev opt-in.
    const PortalProbeResult portal = ProbePortalForSession(session);
    const WaylandHotkeyBackend wayland = WaylandHotkeyBackendFromSettings(settings);
    const HotkeyBackendPlan plan =
        PlanHotkeyBackend(session == Session::X11, session == Session::Wayland, wayland, portal,
                          evdev_enabled, X11BuildEnabled());
    if (session == Session::Wayland) {
        lwf::Log::Info(std::string("wayland hotkey: portal=") + ToString(portal) +
                       " backend=" + ToString(plan.token) + " (wayland_hotkey_backend=" +
                       ToString(wayland) + ")");
        if (plan.token == HotkeyBackendToken::PortalUnsupported) {
            lwf::Log::Warning(
                "Wayland session: this desktop's xdg-desktop-portal does not implement "
                "org.freedesktop.portal.GlobalShortcuts (Ubuntu 24.04's GNOME 46 does not); "
                "hold-to-talk falls back to the evdev opt-in (input group) or the --trigger "
                "toggle (docs/UBUNTU_DEPS.md)");
        }
    }
    if (plan.try_x11) {
        try {
            auto listener = std::make_unique<LinuxHotkeyListener>(bindings, options);
            listener->Start();
            lwf::Log::Info("hotkey backend: X11 grabs");
            return listener;
        } catch (const std::exception& e) {
            lwf::Log::Error(std::string("X11 hotkey failed to start: ") + e.what());
            SharedNotifier().Notify("Hotkey error", e.what(), 6000, LinuxNotifier::Urgency::Normal);
            // Fall through: evdev is still worth trying (XWayland grabs can
            // fail while /dev/input still works).
        }
    }
    if (plan.try_portal) {
#ifdef LWF_HAVE_DBUS
        try {
            auto listener = std::make_unique<LinuxHotkeyPortal>(bindings, options);
            listener->Start();
            lwf::Log::Info("hotkey backend: portal (GlobalShortcuts)");
            return listener;
        } catch (const std::exception& e) {
            lwf::Log::Error(std::string("portal hotkey failed to start: ") + e.what());
            SharedNotifier().Notify("Hotkey error", e.what(), 6000, LinuxNotifier::Urgency::Normal);
        }
#else
        lwf::Log::Error("Wayland session: the GlobalShortcuts portal is available but this build "
                        "has no libdbus-1; falling back");
#endif
    }
    if (plan.try_evdev) {
        try {
            auto listener = std::make_unique<LinuxHotkeyEvdev>(bindings, options);
            listener->Start();
            lwf::Log::Info("hotkey backend: evdev (opt-in)");
            return listener;
        } catch (const std::exception& e) {
            lwf::Log::Error(std::string("evdev hotkey failed to start: ") + e.what());
            SharedNotifier().Notify("Hotkey error", e.what(), 6000, LinuxNotifier::Urgency::Normal);
        }
    } else if (session == Session::Wayland) {
        if (plan.token == HotkeyBackendToken::Portal) {
            lwf::Log::Warning(
                "Wayland session: the GlobalShortcuts portal backend did not start and "
                "hotkey_evdev_enabled is off; no global hotkey (enable it in the TUI - needs the "
                "`input` group, see docs/UBUNTU_DEPS.md - or use the --trigger toggle)");
        } else {
            lwf::Log::Warning(
                "Wayland session without hotkey_evdev_enabled: no global hotkey; "
                "enable it in the TUI (needs the `input` group, see docs/UBUNTU_DEPS.md)");
        }
    } else if (!X11BuildEnabled()) {
        lwf::Log::Warning("built without X11: no global hotkey backend available");
    }
    return nullptr;
}

std::unique_ptr<LinuxTextInjector> CreateTextInjector() {
    auto injector = std::make_unique<LinuxTextInjector>();
    return injector;
}


std::string DaemonLockFile() {
    // P1-10: resolve the same canonical path SingleInstance locks (under
    // $XDG_RUNTIME_DIR, else the per-user lwf data dir - never /tmp), so
    // the TUI's SIGHUP targeting always finds the daemon's lock file.
    return SingleInstance::LockFilePath("localwisperflow-daemon");
}

int ReadDaemonPid() {
    std::ifstream file(DaemonLockFile());
    int pid = 0;
    if (!(file >> pid) || pid <= 0 || !IsProcessAlive(pid)) {
        return 0;
    }
    // R12-1/R12-4: liveness is not identity. After a daemon crash the pid can
    // belong to an unrelated recycled process; reporting it as "running
    // (pid N)" (status/doctor) or SIGHUPing it (TUI save, default action =
    // terminate) is worse than reporting no daemon. The stale lock file is
    // left in place like before: it is flock-authoritative for the next
    // daemon start, which truncates and rewrites it.
    if (!IsDaemonProcess(pid)) {
        lwf::Log::Warning("daemon lock file holds pid " + std::to_string(pid) +
                          ", which no longer identifies as the Local WisperFlow daemon "
                          "(crashed daemon, recycled pid); treating the daemon as not running");
        return 0;
    }
    return pid;
}

bool IsProcessAlive(int pid) {
    if (pid <= 0) {
        return false;
    }
    return ::kill(pid, 0) == 0;
}

bool SendReloadToDaemon(int pid) {
    if (pid <= 0) {
        return false;
    }
    // R12-1: re-verify identity at signal time. SIGHUP's default action is
    // termination, and the pid read from the lock file can have been
    // recycled between the read and this call; never signal an unverified
    // pid.
    if (!IsProcessAlive(pid) || !IsDaemonProcess(pid)) {
        return false;
    }
    return ::kill(pid, SIGHUP) == 0;
}

}  // namespace lwf::linuxplatform
