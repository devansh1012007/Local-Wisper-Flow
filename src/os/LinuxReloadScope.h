#pragma once

// Linux SIGHUP reload-scope log lines (issue #141, follow-up to the live
// privacy switches).
//
// After every SIGHUP reload the daemon logs which config keys the reload
// applied live and which it did not. That line used to be a hand-written
// string literal in main.cpp, and it drifted from the code: it still listed
// preroll_enabled and preroll_ms as restart-only and folded history_enabled
// into a "history_*" restart-only wildcard after both switches had gone live.
//
// The schema's hot_apply flag is the single source of truth for "applies on
// reload" (kink 3, 2026-12-19): the TUI labels and MarkSaved's restart list
// already read it (SettingsMenuModel::LinuxKeyAppliesOnReload). This helper
// partitions the schema keys by that flag (SettingsStore::IsHotApply), so the
// log lines are derived from the same flag and cannot drift again.
//
// Two levels, on purpose (review 2026-12-29). The Info line names the live
// keys - the short, actionable list - and reduces the restart-only side to a
// count. Naming every restart-only key at Info made a ~1.2 KB line that also
// listed Windows-only keys (hotkey_code, mini_x, mini_y, ...) which a Linux
// restart never reads either, so "NOT applied" read as a promise a restart
// would keep. The full restart-only list is emitted at Debug level instead.
//
// Pure formatting: no X11 headers, unit-testable on any platform.

#include <cstddef>
#include <string>
#include <vector>

class SettingsStore;

namespace lwf::linuxplatform {

// The reload scope for one reload, partitioned by the schema's hot_apply flag.
struct ReloadScope {
    // hot_apply=true keys joined with ", " in input order; empty when none.
    std::string live_text;
    // hot_apply=false keys joined with ", " in input order; empty when none.
    std::string restart_only_text;
    std::size_t restart_only_count = 0;

    // The Info-level line. Shape:
    //   config reloaded (live: a, b); 2 restart-only keys not applied on
    //   reload (restart required, or not read on this platform)
    // An empty live list renders "live: none"; the restart-only clause is
    // omitted when no key is restart-only; the noun is singular for exactly
    // one key.
    std::string InfoLine() const;

    // The Debug-level line naming every restart-only key. Shape:
    //   config reload: restart-only keys not applied: c, d
    // An empty list renders "none".
    std::string DebugLine() const;
};

// Partitions `keys` by store.IsHotApply(key). Input order is preserved inside
// each segment, so a caller that passes SettingsStore::Schema() gets the
// schema order. A key the schema does not know is restart-only (IsHotApply is
// false for it), which is the conservative side: the line never promises
// "live" for a key the reload cannot have applied.
//
// hot_apply is static schema data, so every SettingsStore selects the same
// side for a key; the store is the daemon's own handle and the single source
// the daemon already reads the flag from.
//
// The daemon passes every schema key, because a SIGHUP reload re-reads the
// whole file and the reload block keeps no before/after snapshot to diff
// against.
ReloadScope FormatReloadScope(const std::vector<std::string>& keys,
                              const SettingsStore& store);

}  // namespace lwf::linuxplatform
