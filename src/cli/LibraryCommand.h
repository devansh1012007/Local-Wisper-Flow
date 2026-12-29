#pragma once

// Issue #86 (2026-12-28): `local-wisper-flow dictionary | snippet | history`
// - the CLI front for the three text stores so Linux users never hand-edit
// JSON. Layers here are pure-ish (they touch only the paths they are
// handed); main.cpp resolves the data-dir paths and prints the returned
// lines. Dictionary mutations go through DictionaryStore (the editable
// front of the same dictionary.json the daemon's live PersonalDictionary
// reads - the two readers are in lockstep by contract, W02-6); snippet
// mutations write the exact array shape SnippetStore::Load parses; history
// rides HistoryStore directly (list = Search, clear = Clear, copy-out =
// Export).
//
// Live reload: mutations print the "applies on the next daemon start or
// SIGHUP reload" line - the daemon reloads all three stores on SIGHUP.

#include <string>
#include <vector>

namespace lwf::cli::library {

struct CommandResult {
    int exit_code = 0;
    std::vector<std::string> lines;  // stdout lines, printed by the glue
};

// dictionary.json: `list [QUERY]` | `add PHRASE [REPLACEMENT]` |
// `remove PHRASE` | `clear`. Unknown/missing action -> usage lines,
// exit 2 (the model/autostart convention for argument errors).
CommandResult Dictionary(const std::string& dictionary_path, const std::string& action,
                         const std::vector<std::string>& args);

// snippets.json: `list` | `add TRIGGER EXPANSION` | `remove TRIGGER` |
// `clear`.
CommandResult Snippets(const std::string& snippets_path, const std::string& action,
                       const std::vector<std::string>& args);

// history.jsonl: `list [QUERY]` | `clear` | `export [PATH]`.
// max_entries/max_age_days mirror the daemon's construction so compaction
// behavior is identical; the enabled flag is NOT consulted - the CLI reads
// what the file holds (the config flag gates recording, not reading).
CommandResult History(const std::string& history_path, int max_entries, int max_age_days,
                      const std::string& action, const std::vector<std::string>& args);

}  // namespace lwf::cli::library
