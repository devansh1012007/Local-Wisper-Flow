#include "core/PersonalDictionary.h"
#include "core/DictionaryStore.h"  // W02-7: lwf::IsWordChar, the shared boundary rule
#include "core/Log.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

namespace {

std::string ToLowerUtf8Safe(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x80) {
            out.push_back(static_cast<char>(std::tolower(u)));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

struct Token {
    std::size_t begin;
    std::size_t end;
};

// Deliberately DIFFERENT from lwf::IsWordChar (W02-7): this tokenizes the
// text for glossary word matching, and a non-ASCII byte must be a word
// character HERE or CJK dictionary words could never be recognized as
// tokens at all. lwf::IsWordChar governs only the boundary checks of the
// whole-word matchers; do not "unify" this function with it.
std::vector<Token> WordTokens(const std::string& text) {
    std::vector<Token> tokens;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char u = static_cast<unsigned char>(text[i]);
        if (std::isalnum(u) == 0 && u < 0x80) {
            ++i;
            continue;
        }
        const std::size_t begin = i;
        while (i < text.size()) {
            const unsigned char w = static_cast<unsigned char>(text[i]);
            if (std::isalnum(w) != 0 || w >= 0x80) {
                ++i;
            } else {
                break;
            }
        }
        tokens.push_back({begin, i});
    }
    return tokens;
}

bool WholeWordFindInsensitive(const std::string& text, const std::string& needle,
                              std::size_t search_from,
                              std::size_t& out_begin, std::size_t& out_end) {
    const std::string lowered = ToLowerUtf8Safe(text);
    const std::string target = ToLowerUtf8Safe(needle);
    if (target.empty()) {
        return false;
    }
    std::size_t pos = search_from;
    for (;;) {
        pos = lowered.find(target, pos);
        if (pos == std::string::npos) {
            return false;
        }
        const std::size_t after = pos + target.size();
        const bool left_ok = pos == 0 || !lwf::IsWordChar(text[pos - 1]);
        const bool right_ok =
            after >= text.size() || !lwf::IsWordChar(text[after]);
        if (left_ok && right_ok) {
            out_begin = pos;
            out_end = after;
            return true;
        }
        ++pos;
    }
}

// W02-3: quarantine a corrupt/unreadable dictionary.json under the
// repo-wide "<name>.bad" convention - a mirror of MoveToBad in
// DictionaryStore.cpp (kept local so each store owns its diagnostics;
// wording and retry logic identical).
void MoveToBad(const std::string& path) {
    std::error_code ec;
    std::filesystem::rename(path, path + ".bad", ec);
    if (ec) {
        std::error_code remove_ec;
        std::filesystem::remove(path + ".bad", remove_ec);
        ec.clear();
        std::filesystem::rename(path, path + ".bad", ec);
    }
    if (ec) {
        lwf::Log::Warning("personal dictionary: could not rename corrupt file to .bad: " +
                     ec.message());
    }
}

}

bool PersonalDictionary::Load(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        return false;
    }
    nlohmann::json json;
    try {
        file >> json;
    } catch (const nlohmann::json::exception&) {
        // W02-3: the corrupt-file contract the sibling stores already
        // follow (DictionaryStore.cpp) - quarantine to <name>.bad, warn,
        // start empty. The old silent `return false` left a corrupt
        // dictionary.json re-parsed (and re-failed) on every restart with
        // zero signal anywhere.
        file.close();
        MoveToBad(path);
        lwf::Log::Warning("personal dictionary: corrupt file renamed to .bad: " + path);
        words_.clear();
        replacements_.clear();
        loaded_ = false;
        return false;
    }

    std::vector<std::string> words;
    std::vector<std::pair<std::string, std::string>> replacements;

    if (json.is_array()) {
        for (const auto& element : json) {
            if (element.is_string()) {
                words.push_back(element.get<std::string>());
            }
        }
    } else if (json.is_object()) {
        // W02-6: DictionaryStore::Save writes the v2 shape
        // {"schema_version": 2, "entries": [{"id":.., "phrase":..,
        // "replacement":..}]}, and both classes read the same dictionary.json.
        // This live reader must parse that shape too, or dictionary
        // enforcement silently no-ops on a v2 file. The dispatch mirrors
        // DictionaryStore::ParseAny so the two readers stay in lockstep on
        // every input (same supported shapes, same "unsupported" verdict).
        const bool is_v2 = json.contains("schema_version") &&
                           json["schema_version"].is_number() &&
                           json["schema_version"].get<std::int64_t>() == 2;
        if (is_v2) {
            if (json.contains("entries") && json["entries"].is_array()) {
                for (const auto& element : json["entries"]) {
                    // R02-2 (same rule as the legacy loops): never trust
                    // the JSON type - malformed entries are skipped, not
                    // thrown.
                    if (!element.is_object() || !element.contains("phrase") ||
                        !element["phrase"].is_string()) {
                        continue;
                    }
                    const std::string phrase = element["phrase"].get<std::string>();
                    if (element.contains("replacement") &&
                        element["replacement"].is_string() &&
                        !element["replacement"].get<std::string>().empty()) {
                        replacements.emplace_back(
                            phrase, element["replacement"].get<std::string>());
                    } else {
                        words.push_back(phrase);
                    }
                }
            }
        } else if (!json.contains("schema_version") &&
                   (json.contains("words") || json.contains("replacements"))) {
            // Legacy map shape. RV-FC N1 (post-fix review): only files with
            // NO schema_version key may take the legacy branch - a file that
            // declares a schema_version we do not support (1, 3, corrupt
            // hybrid) must get DictionaryStore's verdict (unsupported ->
            // quarantine below), not a silent legacy load.
            if (json.contains("words") && json["words"].is_array()) {
                for (const auto& element : json["words"]) {
                    if (element.is_string()) {
                        words.push_back(element.get<std::string>());
                    }
                }
            }
            if (json.contains("replacements") && json["replacements"].is_array()) {
                for (const auto& element : json["replacements"]) {
                    // R02-2: is_object/contains do not guarantee the values are
                    // strings; a non-string from/to would throw type_error out
                    // of Load(). Skip malformed entries, like the words loop.
                    if (element.is_object() && element.contains("from") &&
                        element.contains("to") && element["from"].is_string() &&
                        element["to"].is_string()) {
                        replacements.emplace_back(element["from"].get<std::string>(),
                                                  element["to"].get<std::string>());
                    }
                }
            }
        } else {
            file.close();
            MoveToBad(path);
            lwf::Log::Warning("personal dictionary: unsupported file renamed to .bad: " + path);
            words_.clear();
            replacements_.clear();
            loaded_ = false;
            return false;
        }
    } else {
        file.close();
        MoveToBad(path);
        lwf::Log::Warning("personal dictionary: unsupported file renamed to .bad: " + path);
        words_.clear();
        replacements_.clear();
        loaded_ = false;
        return false;
    }

    words.erase(std::remove_if(words.begin(), words.end(),
                               [](const std::string& w) {
                                   return w.empty() || w.size() > 60;
                               }),
                words.end());

    // W02-1: reject self-containing replacement pairs at load - a `to` that
    // contains its own `from` as a whole word ("wisper" -> "wisper flow")
    // makes the rewrite loop grow the text forever. DictionaryStore::Add /
    // Update / ImportJson reject exactly this pair ("replacement cannot
    // contain the phrase"); the daemon's live reader enforces the same
    // rule at load time so hand-edited or foreign files cannot reach
    // Enforce with such a pair. (Enforce is also bounded now, but the
    // pair is never what the user meant.)
    std::vector<std::pair<std::string, std::string>> safe_replacements;
    safe_replacements.reserve(replacements.size());
    for (const auto& [from, to] : replacements) {
        std::size_t begin = 0;
        std::size_t end = 0;
        if (WholeWordFindInsensitive(to, from, 0, begin, end)) {
            lwf::Log::Warning("personal dictionary: replacement '" + to +
                              "' cannot contain the phrase '" + from + "' - pair skipped");
            continue;
        }
        safe_replacements.emplace_back(from, to);
    }

    words_ = std::move(words);
    replacements_ = std::move(safe_replacements);
    loaded_ = true;
    return true;
}

void PersonalDictionary::SetWords(std::vector<std::string> words) {
    words_ = std::move(words);
    loaded_ = true;
}

void PersonalDictionary::SetReplacements(
    std::vector<std::pair<std::string, std::string>> replacements) {
    replacements_ = std::move(replacements);
}

void PersonalDictionary::AddWord(std::string word) {
    const std::string trimmed = [](const std::string& input) {
        const std::size_t begin = input.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos) {
            return std::string();
        }
        const std::size_t end = input.find_last_not_of(" \t\r\n");
        return input.substr(begin, end - begin + 1);
    }(word);
    if (trimmed.empty()) {
        return;
    }
    words_.erase(std::remove(words_.begin(), words_.end(), trimmed), words_.end());
    words_.insert(words_.begin(), trimmed);
    loaded_ = true;
}

const std::vector<std::string>& PersonalDictionary::Words() const {
    return words_;
}

const std::vector<std::pair<std::string, std::string>>& PersonalDictionary::Replacements()
    const {
    return replacements_;
}

bool PersonalDictionary::Loaded() const {
    return loaded_;
}

std::string PersonalDictionary::InitialPrompt(std::size_t cap_chars) const {
    if (words_.empty()) {
        return {};
    }
    std::string listing = "Glossary: ";
    std::size_t used = 0;
    std::size_t included = 0;
    for (const std::string& word : words_) {
        const std::size_t needed = word.size() + (included > 0 ? 2 : 0);
        if (listing.size() + needed > cap_chars) {
            lwf::Log::Warning("personal dictionary prompt truncated at " +
                         std::to_string(included) + " of " +
                         std::to_string(words_.size()) + " words");
            break;
        }
        if (included > 0) {
            listing += ", ";
        }
        listing += word;
        used += needed;
        ++included;
    }
    return included > 0 ? listing : std::string();
}

std::size_t PersonalDictionary::EditDistance(const std::string& a, const std::string& b) {
    const std::size_t rows = a.size() + 1;
    const std::size_t cols = b.size() + 1;
    if (rows * cols > 64 * 64) {
        return 999;
    }
    std::vector<std::size_t> previous(cols, 0);
    std::vector<std::size_t> current(cols, 0);
    for (std::size_t c = 0; c < cols; ++c) {
        previous[c] = c;
    }
    for (std::size_t r = 1; r < rows; ++r) {
        current[0] = r;
        for (std::size_t c = 1; c < cols; ++c) {
            const std::size_t substitution = previous[c - 1] + (a[r - 1] == b[c - 1] ? 0 : 1);
            const std::size_t deletion = previous[c] + 1;
            const std::size_t insertion = current[c - 1] + 1;
            current[c] = std::min({substitution, deletion, insertion});
        }
        std::swap(previous, current);
    }
    return previous[cols - 1];
}

std::string PersonalDictionary::Enforce(const std::string& text, bool fuzzy_enabled) const {
    std::string out = text;

    for (const auto& [from, to] : replacements_) {
        // W02-1: resume the search AFTER the inserted expansion instead of
        // restarting from the beginning of the text (the idiom
        // SnippetStore::Expand has used all along). Restarting re-found the
        // phrase inside its own just-inserted expansion for a self-containing
        // pair ("wisper" -> "wisper flow") and grew the text forever -
        // unbounded memory plus a permanently hung engine thread on the
        // first matching transcript.
        std::size_t search_from = 0;
        // Defense in depth (W02-1): with the resume idiom every pass
        // consumes at least one character of the remaining search region, so
        // a pair can never legitimately run more passes than the text had
        // characters when its rewrite started. The cap turns any future
        // load-path or matcher bug back into a bounded, logged no-op
        // instead of a daemon hang (SetReplacements injects pairs without
        // the load-time validation, so Enforce must survive bad input).
        const std::size_t max_passes = out.size() + 1;
        std::size_t passes = 0;
        for (;;) {
            if (++passes > max_passes) {
                lwf::Log::Warning("personal dictionary: replacement '" + from +
                                  "' produced too many rewrites; rewrites for this "
                                  "text were skipped");
                out = text;
                break;
            }
            std::size_t begin = 0;
            std::size_t end = 0;
            if (!WholeWordFindInsensitive(out, from, search_from, begin, end)) {
                break;
            }
            std::string result = out.substr(0, begin) + to + out.substr(end);
            if (result == out) {
                break;
            }
            out = std::move(result);
            search_from = begin + to.size();
        }
    }

    const std::vector<Token> tokens = WordTokens(out);
    std::string rebuilt;
    std::size_t last = 0;
    for (const Token& token : tokens) {
        const std::string original = out.substr(token.begin, token.end - token.begin);
        const std::string lowered = ToLowerUtf8Safe(original);
        std::string replacement_word;

        for (const std::string& word : words_) {
            if (ToLowerUtf8Safe(word) == lowered && word != original) {
                replacement_word = word;
                break;
            }
        }

        if (replacement_word.empty() && fuzzy_enabled && original.size() >= 6) {
            for (const std::string& word : words_) {
                if (word.size() < 6) {
                    continue;
                }
                if (ToLowerUtf8Safe(word) == lowered) {
                    break;
                }
                if (EditDistance(ToLowerUtf8Safe(word), lowered) == 1) {
                    replacement_word = word;
                    break;
                }
            }
        }

        rebuilt += out.substr(last, token.begin - last);
        rebuilt += replacement_word.empty() ? original : replacement_word;
        last = token.end;
    }
    rebuilt += out.substr(last);
    return rebuilt;
}
