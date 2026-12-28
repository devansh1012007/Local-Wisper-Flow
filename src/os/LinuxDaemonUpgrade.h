#pragma once

// Issue #78 (Linux): a running daemon does not notice a package upgrade.
//
// dpkg replaces the executable by extracting the new file next to the old
// one and renaming it over /usr/lib/local-wisper-flow/local-wisper-flow.
// A daemon that is running at that moment keeps the OLD inode mapped; the
// kernel reports that through /proc/<pid>/exe, whose target then ends in
// the d_path() marker " (deleted)". The process only runs the new version
// after a restart, and nothing else restarts it: the unit is a systemd USER
// unit (packaging/localwisperflow.service), dpkg does not know about it and
// the daemon's SIGHUP reload re-reads the config, not the executable.
//
// Two halves fix this: packaging/debian/postinst asks each affected user's
// manager to try-restart the unit on upgrade (best-effort - root cannot
// assume a session), and this helper lets the daemon notice the condition
// itself and log the restart command. Xlib-free on purpose: lwf_tests is
// built without X11, so the decision lives here as a pure predicate.

#include <string>

namespace lwf::linuxplatform {

// True when a /proc/<pid>/exe readlink target ends in the exact kernel
// marker " (deleted)" (a leading space, lowercase, no trailing text). A
// readlink result never carries anything after the marker, so "ends with"
// is the whole contract.
bool HasDeletedSuffix(const std::string& exe_target);

// True when THIS process's executable was replaced or removed on disk after
// it started: readlink("/proc/self/exe") ends in " (deleted)". False when
// the probe itself fails (no /proc, unreadable link) - an unknown state is
// never reported as a replacement.
bool ExecutableReplacedOnDisk();

// The one-line hint the daemon logs on reload while the condition holds.
// Names the documented restart path for a unit-managed daemon (systemctl
// --user restart) and the unit the application installs (cli/Autostart.h
// kUnitName - pinned by test). The command is scoped "under systemd": for
// a daemon started by hand it would only start the unit, whose process
// exits on the single-instance lock conflict while the old daemon keeps
// running, so the hint also tells that case to stop and start again.
const char* UpgradeRestartNotice();

}  // namespace lwf::linuxplatform
