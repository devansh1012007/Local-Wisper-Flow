#include "cli/LibraryCommand.h"

#include "core/AtomicFile.h"
#include "core/DictionaryStore.h"
#include "core/HistoryStore.h"
#include "core/SnippetStore.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace lwf::cli::library {
namespace {

CommandResult Usage(const std::vector<std::string>& lines) {
    CommandResult result;
    result.exit_code = 2;
    result.lines = lines;
    return result;
}

CommandResult Ok(const std::vector<std::string>& lines) {
    CommandResult result;
    result.lines = lines;
    return result;
}

CommandResult Fail(const std::string& line) {
    CommandResult result;
    result.exit_code = 1;
    result.lines = {line};
    return result;
}

// The shared "when does this apply" line for every mutation (the daemon
// loads all three stores at start and on SIGHUP reload).
const char* const kAppliesOnReload =
    "applies on the next daemon start or SIGHUP reload";

// History line: "2026-12-28 13:57  123 ms  12 words  the text ..." - the
// timestamp renders in UTC (the CLI has no locale assumptions) and the
// text is truncated for a readable table.
std::string FormatHistoryEntry(const HistoryEntry& entry) {
    std::ostringstream stamp;
    const std::time_t seconds = static_cast<std::time_t>(entry.timestamp);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    stamp << std::put_time(&utc, "%Y-%m-%d %H:%M:%S");

    std::string text = entry.text;
    if (text.size() > 72) {
        text.resize(72);
        text += "...";
    }
    std::ostringstream line;
    line << stamp.str() << "  " << entry.duration_ms << " ms  " << text;
    if (!entry.language.empty()) {
        line << "  [" << entry.language << "]";
    }
    return line.str();
}

}  // namespace

CommandResult Dictionary(const std::string& dictionary_path, const std::string& action,
                         const std::vector<std::string>& args) {
    if (action == "list") {
        if (args.size() > 1) {
            return Usage({"usage: local-wisper-flow dictionary list [QUERY]"});
        }
        DictionaryStore store(dictionary_path);
        if (!store.Load() && !store.Loaded()) {
            return Fail("could not load " + dictionary_path +
                        " (corrupt files are renamed .bad by the loader; "
                        "a missing file starts empty - run add to create it)");
        }
        const std::vector<DictionaryStore::Entry> entries =
            args.empty() ? store.Entries() : store.Search(args[0]);
        if (entries.empty()) {
            return Ok({"no entries in the dictionary" +
                       (args.empty() ? std::string() : " matching '" + args[0] + "'")});
        }
        std::vector<std::string> lines;
        for (const DictionaryStore::Entry& entry : entries) {
            if (entry.has_replacement) {
                lines.push_back(entry.phrase + " -> " + entry.replacement);
            } else {
                lines.push_back(entry.phrase);
            }
        }
        return Ok(lines);
    }
    if (action == "add") {
        if (args.empty() || args.size() > 2) {
            return Usage({"usage: local-wisper-flow dictionary add PHRASE [REPLACEMENT]",
                          "  (a PHRASE alone adds a vocabulary word; PHRASE + REPLACEMENT",
                          "   adds a correction)"});
        }
        DictionaryStore store(dictionary_path);
        store.Load();
        std::string error;
        if (!store.Add(args[0], args.size() > 1 ? args[1] : "", &error)) {
            return Fail(error.empty() ? "add refused" : error);
        }
        if (!store.Save()) {
            return Fail("could not write " + dictionary_path);
        }
        return Ok({(args.size() > 1 ? "added correction: " + args[0] + " -> " + args[1]
                                     : "added word: " + args[0]),
                   kAppliesOnReload});
    }
    if (action == "remove") {
        if (args.size() != 1) {
            return Usage({"usage: local-wisper-flow dictionary remove PHRASE"});
        }
        DictionaryStore store(dictionary_path);
        store.Load();
        // Remove by PHRASE (the CLI-friendly key): first exact match.
        for (const DictionaryStore::Entry& entry : store.Entries()) {
            if (entry.phrase == args[0]) {
                if (!store.Remove(entry.id)) {
                    return Fail("could not remove '" + args[0] + "'");
                }
                if (!store.Save()) {
                    return Fail("could not write " + dictionary_path);
                }
                return Ok({"removed: " + args[0], kAppliesOnReload});
            }
        }
        return Fail("not in the dictionary: " + args[0]);
    }
    if (action == "clear") {
        if (!args.empty()) {
            return Usage({"usage: local-wisper-flow dictionary clear"});
        }
        DictionaryStore store(dictionary_path);
        store.Load();
        store.Clear();
        if (!store.Save()) {
            return Fail("could not write " + dictionary_path);
        }
        return Ok({"cleared the dictionary", kAppliesOnReload});
    }
    return Usage({"usage: local-wisper-flow dictionary list [QUERY] | add PHRASE "
                  "[REPLACEMENT] | remove PHRASE | clear"});
}

CommandResult Snippets(const std::string& snippets_path, const std::string& action,
                       const std::vector<std::string>& args) {
    // The loader's own rules, enforced at write time too: non-empty trigger,
    // expansion <= 4000 chars, duplicate triggers rejected (the loader's
    // "last wins" is a file-corruption tolerance, not a UI contract).
    // SnippetStore/HistoryStore carry mutexes (non-movable), so each branch
    // constructs its own instance instead of returning one from a lambda.
    const auto write = [&](const std::vector<SnippetStore::Entry>& entries) {
        nlohmann::json root = nlohmann::json::array();
        for (const SnippetStore::Entry& entry : entries) {
            root.push_back(nlohmann::json{{"trigger", entry.trigger},
                                          {"expansion", entry.expansion}});
        }
        return lwf::WriteAtomic(snippets_path, root.dump(4) + "\n");
    };

    if (action == "list") {
        if (!args.empty()) {
            return Usage({"usage: local-wisper-flow snippet list"});
        }
        SnippetStore store;
        store.Load(snippets_path);
        std::vector<std::string> lines;
        for (const std::string& warning : store.Warnings()) {
            // Surface loader warnings (duplicate triggers etc.) before the list.
            lines.push_back("warning: " + warning);
        }
        if (store.Entries().empty()) {
            if (lines.empty()) {
                return Ok({"no snippets defined"});
            }
            // A file existed but nothing parsed - show the warnings, not a
            // silent "no snippets" claim.
            CommandResult result;
            result.lines = lines;
            return result;
        }
        for (const SnippetStore::Entry& entry : store.Entries()) {
            std::string expansion = entry.expansion;
            if (expansion.size() > 48) {
                expansion.resize(48);
                expansion += "...";
            }
            lines.push_back(entry.trigger + " -> " + expansion);
        }
        return Ok(lines);
    }
    if (action == "add") {
        if (args.size() != 2) {
            return Usage({"usage: local-wisper-flow snippet add TRIGGER EXPANSION"});
        }
        if (args[0].empty()) {
            return Fail("trigger must not be empty");
        }
        if (args[1].size() > 4000) {
            return Fail("expansion over 4000 chars refused (the loader's limit)");
        }
        SnippetStore store;
        store.Load(snippets_path);
        std::vector<SnippetStore::Entry> entries = store.Entries();
        for (const SnippetStore::Entry& entry : entries) {
            if (entry.trigger == args[0]) {
                return Fail("snippet '" + args[0] + "' already exists - remove it first");
            }
        }
        entries.push_back(SnippetStore::Entry{args[0], args[1]});
        if (!write(entries)) {
            return Fail("could not write " + snippets_path);
        }
        return Ok({"added snippet: " + args[0], kAppliesOnReload});
    }
    if (action == "remove") {
        if (args.size() != 1) {
            return Usage({"usage: local-wisper-flow snippet remove TRIGGER"});
        }
        SnippetStore store;
        store.Load(snippets_path);
        std::vector<SnippetStore::Entry> entries = store.Entries();
        const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& e) {
            return e.trigger == args[0];
        });
        if (it == entries.end()) {
            return Fail("not defined: " + args[0]);
        }
        entries.erase(it);
        if (!write(entries)) {
            return Fail("could not write " + snippets_path);
        }
        return Ok({"removed snippet: " + args[0], kAppliesOnReload});
    }
    if (action == "clear") {
        if (!args.empty()) {
            return Usage({"usage: local-wisper-flow snippet clear"});
        }
        if (!write({})) {
            return Fail("could not write " + snippets_path);
        }
        return Ok({"cleared the snippets", kAppliesOnReload});
    }
    return Usage({"usage: local-wisper-flow snippet list | add TRIGGER EXPANSION | "
                  "remove TRIGGER | clear"});
}

CommandResult History(const std::string& history_path, int max_entries, int max_age_days,
                      const std::string& action, const std::vector<std::string>& args) {
    // HistoryStore(path, enabled, keep_raw, max_entries, max_age_days):
    // the CLI always constructs read-write for list/clear/export; `enabled`
    // gates recording in the daemon, not reading here (see the header).
    // Non-movable store (mutex member): each branch constructs its own.
    const auto entries_of = [&](const std::string& query) {
        HistoryStore history(history_path, /*enabled=*/true, /*keep_raw=*/false,
                              max_entries, max_age_days);
        return history.Search(query, 1000);
    };

    if (action == "list") {
        if (args.size() > 1) {
            return Usage({"usage: local-wisper-flow history list [QUERY]"});
        }
        const auto entries = entries_of(args.empty() ? "" : args[0]);
        if (entries.empty()) {
            return Ok({"no history entries" +
                       (args.empty() ? std::string() : " matching '" + args[0] + "'")});
        }
        std::vector<std::string> lines;
        lines.reserve(entries.size());
        for (const HistoryEntry& entry : entries) {
            lines.push_back(FormatHistoryEntry(entry));
        }
        return Ok(lines);
    }
    if (action == "clear") {
        if (!args.empty()) {
            return Usage({"usage: local-wisper-flow history clear"});
        }
        HistoryStore history(history_path, /*enabled=*/true, /*keep_raw=*/false,
                              max_entries, max_age_days);
        history.Clear();
        return Ok({"cleared the history (history is disabled in config until re-enabled "
                   "if it was off - the file is gone either way)"});
    }
    if (action == "export") {
        if (args.size() > 1) {
            return Usage({"usage: local-wisper-flow history export [PATH]",
                          "  (default: <data dir>/history-export.json)"});
        }
        HistoryStore history(history_path, /*enabled=*/true, /*keep_raw=*/false,
                              max_entries, max_age_days);
        // The "copy" of the issue's verb list: ExportFile writes the full
        // JSON (raw text included when the store keeps it).
        const std::string target = args.empty() ? history_path + ".export.json" : args[0];
        if (!history.Export(target)) {
            return Fail("could not export to " + target);
        }
        return Ok({"exported " + std::to_string(history.Size()) + " entries to " + target});
    }
    return Usage({"usage: local-wisper-flow history list [QUERY] | clear | export [PATH]"});
}

}  // namespace lwf::cli::library
