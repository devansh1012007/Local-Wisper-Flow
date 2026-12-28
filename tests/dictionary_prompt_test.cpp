// Issue #24 regression pins: the personal dictionary must reach local
// whisper as the initial-prompt prefix.
//
// LocalWhisperProvider is FULL-build-only (needs a whisper model), so the
// wiring cannot run in lwf_tests. The portable half - the bounded prefix
// built from the dictionary words (src/stt/DictionaryPrompt.h) - is unit
// tested here directly, and the FULL-build wiring is pinned as source text
// in the D-9 convention (tests/local_provider_stack_test.cpp): main.cpp
// must feed SetPromptPrefix at startup in both platform blocks and on both
// change hooks (Linux SIGHUP reload, Windows ApplySettings rebuild), and
// LocalWhisperProvider must guard prompt_prefix_ with its own mutex because
// those hooks run on the settings thread while the worker transcribes.

#include "core/PersonalDictionary.h"
#include "stt/DictionaryPrompt.h"
#include "test_env.h"

#include <doctest/doctest.h>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string ReadSourceFile(const std::string& relative) {
    const std::string path = std::string(LWF_SOURCE_DIR) + "/" + relative;
    INFO("path=", path);
    std::ifstream file(path);
    REQUIRE(file.is_open());
    std::ostringstream stream;
    stream << file.rdbuf();
    const std::string text = stream.str();
    REQUIRE_FALSE(text.empty());
    return text;
}

std::size_t CountOccurrences(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    std::size_t pos = text.find(needle);
    while (pos != std::string::npos) {
        ++count;
        pos = text.find(needle, pos + needle.size());
    }
    return count;
}

}  // namespace

TEST_CASE("dictionary prompt prefix renders the word list") {
    PersonalDictionary dict;
    dict.SetWords({"Kubernetes", "PostgreSQL", "WisperFlow"});
    CHECK(DictionaryPromptPrefix(dict) == "Glossary: Kubernetes, PostgreSQL, WisperFlow");
}

TEST_CASE("dictionary prompt prefix is empty for an empty dictionary") {
    PersonalDictionary dict;
    CHECK(DictionaryPromptPrefix(dict).empty());
    // A dictionary that failed to load behaves the same: no words, no prefix.
    const std::string path = lwf_test::TempPath("lwf_dict_prefix_missing.json");
    CHECK_FALSE(dict.Load(path));
    CHECK(DictionaryPromptPrefix(dict).empty());
}

TEST_CASE("dictionary prompt prefix respects its bound and keeps the first words") {
    PersonalDictionary dict;
    std::vector<std::string> words;
    for (int i = 0; i < 80; ++i) {
        words.push_back("term" + std::to_string(100 + i) + "xxxxxxxxxxxx");
    }
    dict.SetWords(words);
    const std::string prefix = DictionaryPromptPrefix(dict);
    CHECK(prefix.size() <= kPromptPrefixCapChars);
    CHECK(prefix.rfind("Glossary: ", 0) == 0);
    CHECK(prefix.find("term100") != std::string::npos);
    CHECK(prefix.find("term179") == std::string::npos);
}

TEST_CASE("the prompt prefix bound leaves room for the rolling context") {
    // LocalWhisperProvider::TranscribeWithPrompt merges the prefix with the
    // E1 rolling context under a 600-char cap and keeps the PREFIX while
    // trimming words off the front of the context - so a prefix near 600
    // would starve the context to zero. The bound must stay well below 600
    // (the merge cap lives in the FULL-build provider, hence the literal).
    CHECK(kPromptPrefixCapChars <= 200);
    CHECK(kPromptPrefixCapChars < 600);
}

TEST_CASE("LocalWhisperProvider guards prompt_prefix_ with its own mutex (#24)") {
    const std::string header = ReadSourceFile("src/stt/LocalWhisperProvider.h");
    const std::string impl = ReadSourceFile("src/stt/LocalWhisperProvider.cpp");

    // The hot-reloadable prefix gets the language_ treatment: a dedicated
    // mutex declared next to the field.
    CHECK(header.find("std::mutex prompt_prefix_mutex_;") != std::string::npos);
    CHECK(header.find("prompt_prefix_;  // guarded by prompt_prefix_mutex_") != std::string::npos);
    // Both sides actually take the lock: the settings-thread writer and the
    // worker-thread read inside RunWhisper (the pre-fix read was unlocked).
    REQUIRE(CountOccurrences(
                impl, "const std::lock_guard<std::mutex> lock(prompt_prefix_mutex_);") == 2);
    // The read path snapshots under the lock instead of aliasing the field
    // straight into MergePrompt.
    CHECK(impl.find("MergePrompt(prompt_prefix, prompt)") != std::string::npos);
    CHECK(impl.find("MergePrompt(prompt_prefix_, prompt)") == std::string::npos);
}

TEST_CASE("main.cpp wires the dictionary prefix at startup and on change (#24)") {
    const std::string main_cpp = ReadSourceFile("src/main.cpp");

    // Both platform blocks include the shared seam (Windows + Linux).
    REQUIRE(CountOccurrences(main_cpp, "#include \"stt/DictionaryPrompt.h\"") == 2);

    // Four wiring sites, one per block per lifecycle point:
    //   Windows startup (after dictionary.Load), Windows ApplySettings
    //   rebuild, Linux daemon startup (LWF_BUILD_FULL), Linux SIGHUP reload
    //   (LWF_BUILD_FULL). Before #24 SetPromptPrefix had zero callers.
    REQUIRE(CountOccurrences(main_cpp, "local_stt->SetPromptPrefix(") == 4);
    REQUIRE(CountOccurrences(main_cpp, "DictionaryPromptPrefix(") == 4);

    // The change hooks must not hand the engine's shared dictionary object
    // to a re-load: the engine worker Enforces from it concurrently and
    // PersonalDictionary is not thread-safe, so the hooks read the file
    // into a fresh local object.
    CHECK(main_cpp.find("PersonalDictionary prompt_dictionary;") != std::string::npos);
    // Windows ApplySettings rebuild: fresh local prompt_dictionary object.
    CHECK(CountOccurrences(main_cpp, "prompt_dictionary.Load(") == 1);
    // Linux SIGHUP reload: the snapshot-swap seam - a brand-new immutable
    // PersonalDictionary loaded and published via pipeline.SetDictionary;
    // the prompt prefix is rebuilt from that same fresh snapshot.
    CHECK(CountOccurrences(main_cpp, "refreshed_dictionary->Load(") == 1);
    CHECK(main_cpp.find(
              "local_stt->SetPromptPrefix(DictionaryPromptPrefix(*refreshed_dictionary));") !=
          std::string::npos);
}
