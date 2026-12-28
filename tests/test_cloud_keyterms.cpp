#include <doctest/doctest.h>

#include "core/CloudKeyterms.h"
#include "core/SettingsStore.h"
#include "test_env.h"

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

// Issue #40 (dictionary consent): the personal dictionary's words ride along
// on cloud STT requests as vendor term hints. CloudDictionaryKeyterms is the
// pure seam that decides the attachment from the stt_cloud_dictionary_off
// opt-out (default false = the pre-#40 behavior), and these pins hold that
// contract without a provider or transport.

namespace {

std::string TempConfigPath(const char* tag) {
    return lwf_test::TempPath("cloud-keyterms-") + "-" + tag + ".json";
}

std::vector<std::string> NumberedWords(std::size_t count) {
    std::vector<std::string> words;
    words.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        words.push_back("term-" + std::to_string(i));
    }
    return words;
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::trunc);
    file << content;
}

}  // namespace

TEST_CASE("cloud keyterms: the opt-out clears the whole dictionary payload") {
    const std::vector<std::string> words = {"Acme", "Jira board", "Zo\xC3\xAB"};
    const std::vector<std::string> forwarded = CloudDictionaryKeyterms(words, true);
    CHECK(forwarded.empty());
}

TEST_CASE("cloud keyterms: without the opt-out the words are forwarded verbatim") {
    const std::vector<std::string> words = {"Acme", "Jira board", "Zo\xC3\xAB"};
    const std::vector<std::string> forwarded = CloudDictionaryKeyterms(words, false);
    REQUIRE(forwarded.size() == words.size());
    for (std::size_t i = 0; i < words.size(); ++i) {
        // Spelling and order are preserved verbatim: the per-term filters
        // (length, word count, separator rules) stay with the per-provider
        // request builders.
        CHECK(forwarded[i] == words[i]);
    }
}

TEST_CASE("cloud keyterms: the payload is bounded at the shared cap") {
    const std::vector<std::string> words = NumberedWords(kCloudKeytermsCap + 50);
    const std::vector<std::string> forwarded = CloudDictionaryKeyterms(words, false);
    REQUIRE(forwarded.size() == kCloudKeytermsCap);
    CHECK(forwarded.front() == words.front());
    CHECK(forwarded.back() == words[kCloudKeytermsCap - 1]);
    // An over-long dictionary is truncated, not an error - the same 200-term
    // cap the per-provider request builders already enforced.
}

TEST_CASE("cloud keyterms: an empty dictionary forwards an empty payload either way") {
    const std::vector<std::string> no_words;
    CHECK(CloudDictionaryKeyterms(no_words, false).empty());
    CHECK(CloudDictionaryKeyterms(no_words, true).empty());
}

TEST_CASE("cloud keyterms: the cap itself is the vendor term cap, no more") {
    // Value pin, not an include: the three vendor caps this mirror tracks are
    // GnaniContract.h kKeytermsCap, ElevenLabsContract.h kKeytermsCap, and
    // MuseContract.h kKeywordsCap, but those contract headers also define
    // endpoint hosts and paths, and endpoint names are confined to
    // src/stt/cloud/ (scripts/check_hygiene.sh), so this TU does not include
    // them and pins the shared value instead - a cap change in any of the
    // three contracts must deliberately update kCloudKeytermsCap and this pin.
    CHECK(kCloudKeytermsCap == 200);
}

TEST_CASE("schema row: stt_cloud_dictionary_off is a Bool defaulting to the pre-#40 behavior") {
    bool found = false;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == kSttCloudDictionaryOffKey) {
            found = true;
            CHECK(entry.type == SettingsStore::Type::Bool);
            CHECK(entry.default_value == 0.0);  // false = terms ride along
        }
    }
    REQUIRE(found);

    const std::string path = TempConfigPath("schema");
    std::remove(path.c_str());
    // Additive-only default: a config that never heard of the key resolves to
    // false (today's request shape), so an absent value cannot silently flip
    // the dictionary attachment either way.
    SettingsStore store(path);
    CHECK(store.GetBool(kSttCloudDictionaryOffKey) == false);

    // The opt-out persists and survives a reload.
    store.SetBool(kSttCloudDictionaryOffKey, true);
    CHECK(store.GetBool(kSttCloudDictionaryOffKey) == true);
    REQUIRE(store.Save());
    SettingsStore reloaded(path);
    CHECK(reloaded.GetBool(kSttCloudDictionaryOffKey) == true);
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

TEST_CASE("schema row: an unreadable value keeps the default, never a silent opt-out") {
    const std::string path = TempConfigPath("wrongtype");
    std::remove(path.c_str());
    WriteFile(path, R"({"stt_cloud_dictionary_off": "yes"})");
    SettingsStore store(path);
    // Wrong-typed config values resolve to the schema default (false = the
    // documented fail-safe choice: the additive contract must not change the
    // request shape existing installs send; the disclosure copy, not a
    // corrupt config, is what informs the user).
    CHECK(store.GetBool(kSttCloudDictionaryOffKey) == false);
    std::remove(path.c_str());
}
