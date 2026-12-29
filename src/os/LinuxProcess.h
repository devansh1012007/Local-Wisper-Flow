#pragma once

// Subprocess plumbing for the Linux port (plan 2026-11-21, changes C05/C06).
//
// fork/execvp with argv vectors — never a shell — so untrusted text (model
// transcripts, notification bodies) can never turn into command syntax. The
// runner is injectable so unit tests can exercise notifier/injector logic
// without spawning real processes.

#include <functional>
#include <string>
#include <vector>

namespace lwf::process {

struct RunResult {
    bool launched = false;   // false: fork/exec failed (see error)
    bool timed_out = false;
    int exit_code = -1;
    std::string output;      // merged stdout+stderr
    std::string error;       // human-readable failure reason
};

// The command to run: executable resolved through PATH plus argv (argv[0] is
// prepended automatically from the executable name).
struct Command {
    std::string executable;
    std::vector<std::string> args;
};

// Runs a command, feeds stdin_data, captures merged stdout/stderr and enforces
// a wall-clock timeout (SIGKILL on expiry). Empty timeout_ms means no timeout.
RunResult Run(const Command& command, const std::string& stdin_data, int timeout_ms);

// Starts `command` and returns without waiting for it (issue #84: the tray
// menu opens the settings TUI, which lives as long as the user keeps it
// open). The child is re-parented to init, so the daemon never holds a zombie
// for it; it leads its own session (setsid: it neither dies with the daemon's
// process group nor holds the daemon's controlling terminal), gets /dev/null
// as stdio, the default signal state and ChildEnvironment() as its
// environment. Returns launched=false with `error` set when the executable
// could not be started (fork or exec failure) - the exec outcome is known
// before this returns. exit_code and timed_out are never set.
RunResult SpawnDetached(const Command& command);

// The environment SpawnDetached hands its child, as NAME=VALUE entries in
// the order of `environ` (issue #84 review: the settings terminal used to
// inherit the daemon's whole environment, API keys included). Only what a
// terminal emulator and the settings TUI need is copied: DISPLAY,
// WAYLAND_DISPLAY, XDG_*, HOME, USER, LOGNAME, LANG, LC_*, TERM, PATH, SHELL,
// DBUS_SESSION_BUS_ADDRESS, XAUTHORITY, LWF_HOME (so the TUI edits the data
// directory the daemon reads), NO_COLOR and ESCDELAY (the TUI's own
// settings). Everything else - in particular every *_API_KEY, *_TOKEN,
// *_SECRET and *_PASSWORD, even under an allowlisted prefix - stays with the
// daemon. Pure: the caller passes `environ`; malformed entries (no '=' or no
// name) are dropped.
bool IsChildEnvironmentName(const std::string& name);
std::vector<std::string> ChildEnvironment(const std::vector<std::string>& environ);

// Convenience overload without stdin.
RunResult Run(const Command& command, int timeout_ms);

// True when the executable exists and is runnable (PATH lookup like which(1)).
bool Exists(const std::string& executable);

// Injectable runner used by LinuxNotifier and LinuxTextInjector so their
// logic stays unit-testable without real subprocesses.
using Runner = std::function<RunResult(const Command&, const std::string&, int)>;

// Returns the real runner as a std::function.
Runner RealRunner();

}  // namespace lwf::process
