#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace lwf {

// W02-7 (post-fix review 2026-12-21): THE word-boundary rule shared by the
// whole-word matchers of all three text stores - DictionaryStore's
// ContainsWholeWord, PersonalDictionary's WholeWordFindInsensitive and
// SnippetStore's WholeWordFind. ASCII letters and digits are word
// characters; every other byte is a boundary, in particular UTF-8
// lead/continuation bytes (>= 0x80: CJK, emoji, accented letters), which
// count as boundaries, NOT word characters.
//
// Rationale (CJK users first): dictionary phrases and snippet triggers are
// ASCII, so a transcript like "你好sig" or "sig🎉" must still match. The
// old snippet rule (byte >= 0x80 is a word character) blocked exactly
// those matches, and the two stores gave opposite verdicts for the same
// neighbor byte. Treating non-ASCII bytes as boundaries keeps an ASCII
// phrase from being glued to surrounding non-ASCII text and matches the
// dictionary side, which has used this rule all along.
inline bool IsWordChar(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return u < 0x80 && std::isalnum(u) != 0;
}

}

class DictionaryStore {
public:
    enum class Source { Manual, Imported };

    struct Entry {
        std::int64_t id = 0;
        std::string phrase;
        std::string replacement;
        bool has_replacement = false;
        bool starred = false;
        Source source = Source::Manual;
        std::int64_t usage_count = 0;
        std::int64_t created_at = 0;
        std::int64_t updated_at = 0;
    };

    static constexpr std::size_t kMaxEntries = 2000;

    explicit DictionaryStore(std::string path);

    bool Load();
    bool Reload();
    bool Save();
    void Clear();

    std::vector<Entry> Entries() const;
    std::vector<Entry> Search(const std::string& query) const;

    bool Add(const std::string& phrase, const std::string& replacement, std::string* error);
    bool Update(std::int64_t id, const std::string& phrase, const std::string& replacement,
                std::string* error);
    bool Remove(std::int64_t id);
    bool SetStarred(std::int64_t id, bool starred);
    bool RecordUsage(std::int64_t id);

    std::string ExportJson() const;
    bool ImportJson(const std::string& content, std::string* error);
    bool ExportFile(const std::string& path) const;
    bool ImportFile(const std::string& path, std::string* error);

    bool Loaded() const;
    std::size_t Size() const;
    const std::string& Path() const;

private:
    std::int64_t NowSeconds() const;
    void SeedLocked();
    // R02-6: shared reset for every load-failure path (corrupt, unsupported,
    // unusable backup).
    void MarkLoadFailedLocked();

    mutable std::mutex mutex_;
    std::string path_;
    std::vector<Entry> entries_;
    std::int64_t next_id_ = 1;
    bool loaded_ = false;
};
