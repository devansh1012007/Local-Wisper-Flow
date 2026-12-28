#pragma once

// Linux SIGHUP reload-scope line (issue #141, follow-up to the live privacy
// switches).
//
// After every SIGHUP reload the daemon logs one line naming the config keys
// the reload applied live and the keys it did NOT apply (they need a
// restart). That line used to be a hand-written string literal in main.cpp,
// and it drifted from the code: it still listed preroll_enabled and
// preroll_ms as restart-only and folded history_enabled into a "history_*"
// restart-only wildcard after both switches had gone live.
//
// The schema's hot_apply flag is the single source of truth for "applies on
// reload" (kink 3, 2026-12-19): the TUI labels and MarkSaved's restart list
// already read it (SettingsMenuModel::LinuxKeyAppliesOnReload). This helper
// partitions a key list by that flag through a caller-supplied predicate, so
// the log line is derived from the same flag and cannot drift again.
//
// Pure string formatting: no X11 headers, unit-testable on any platform.

#include <functional>
#include <string>
#include <vector>

namespace lwf::linuxplatform {

// Formats the reload-scope log line for `keys`. Every key whose is_hot_apply
// returns true is listed under "live:", every other key under "restart-only
// keys NOT applied:". Input order is preserved inside each segment, so a
// caller that passes SettingsStore::Schema() gets the schema order.
//
// Shape (the same skeleton the hand-written line used):
//   config reloaded (live: a, b); restart-only keys NOT applied: c, d
// An empty live list renders "live: none". The restart-only clause is omitted
// when no key is restart-only. The daemon passes every schema key, because a
// SIGHUP reload re-reads the whole file and the reload block keeps no
// before/after snapshot to diff against.
std::string FormatReloadScope(
    const std::vector<std::string>& keys,
    const std::function<bool(const std::string&)>& is_hot_apply);

}  // namespace lwf::linuxplatform
