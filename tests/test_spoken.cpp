#include "Fakes.h"

#include "core/DictationCleanup.h"
#include "core/PersonalDictionary.h"
#include "core/SnippetStore.h"
#include "core/SpokenCommandProcessor.h"
#include "core/TextPipeline.h"

#include <doctest/doctest.h>
#include <atomic>
#include <memory>
#include <thread>
#include <string>

namespace {

using namespace lwf_test;

}

TEST_CASE("each phrase converts to the right character") {
    SpokenCommandProcessor processor;
    processor.SetAggressive(true);

    struct Row {
        std::string spoken;
        std::string expected;
    };
    const Row rows[] = {
        {"alpha new line beta", "alpha\nbeta"},
        {"alpha new paragraph beta", "alpha\n\nbeta"},
        {"alpha period", "alpha."},
        {"alpha full stop", "alpha."},
        {"alpha beta comma gamma", "alpha beta, gamma"},
        {"alpha question mark", "alpha?"},
        {"alpha exclamation mark", "alpha!"},
        {"alpha exclamation point", "alpha!"},
        {"alpha colon beta", "alpha: beta"},
        {"alpha semicolon beta", "alpha; beta"},
        {"open quote hello close quote", "\"hello\""},
        {"bullet point first item", "- first item"},
    };

    for (const Row& row : rows) {
        INFO("spoken=", row.spoken);
        const std::string sentineled = processor.ToSentinels(row.spoken);
        const std::string expanded = processor.ExpandSentinels(sentineled);
        CHECK(expanded == row.expected);
    }
}

TEST_CASE("phrase inside a normal sentence is not converted in conservative mode") {
    SpokenCommandProcessor processor;
    processor.SetAggressive(false);

    CHECK(processor.ToSentinels("a new line of products") == "a new line of products");
    CHECK(processor.ToSentinels("the period of the pendulum") ==
          "the period of the pendulum");
    CHECK(processor.ToSentinels("please add a comma here") == "please add a comma here");
}

TEST_CASE("conservative mode converts isolated segments only") {
    SpokenCommandProcessor processor;
    processor.SetAggressive(false);
    CHECK(processor.ToSentinels("add, comma, here") == "add, LWF_COMMA here");
    CHECK(processor.ToSentinels("hello world. new line. next") ==
          "hello world. LWF_NL next");
}

TEST_CASE("conservative mode preserves punctuation inside numbers, times and domains") {
    SpokenCommandProcessor processor;
    processor.SetAggressive(false);

    struct Row {
        std::string input;
        std::string expected;
    };
    const Row rows[] = {
        {"The result is 3.5, not 3. 5.", "The result is 3.5, not 3. 5."},
        {"The population is 1,000,000 people.", "The population is 1,000,000 people."},
        {"Meet at 10:30, not 10: 30.", "Meet at 10:30, not 10: 30."},
        {"Visit example.com or docs.example.co.uk.", "Visit example.com or docs.example.co.uk."},
        {"Email help@example.com for support.", "Email help@example.com for support."},
    };

    for (const Row& row : rows) {
        INFO("input=", row.input);
        const std::string sentineled = processor.ToSentinels(row.input);
        CHECK(sentineled == row.expected);
        CHECK(processor.ExpandSentinels(sentineled) == row.expected);
    }
}

TEST_CASE("conservative mode still recognizes spoken commands at punctuation boundaries") {
    SpokenCommandProcessor processor;
    processor.SetAggressive(false);

    CHECK(processor.ToSentinels("The value is 3.5. new line. Visit example.com.") ==
          "The value is 3.5. LWF_NL Visit example.com.");
    CHECK(processor.ExpandSentinels(
              processor.ToSentinels("The value is 3.5. new line. Visit example.com.")) ==
          "The value is 3.5.\nVisit example.com.");
}

TEST_CASE("llm that drops a sentinel falls back to raw with commands") {
    ScriptedLlm llm;
    llm.reply = "alpha beta";
    DictationCleanup cleanup(&llm);
    TextPipeline pipeline(cleanup);
    SpokenCommandProcessor processor;
    processor.SetAggressive(true);
    pipeline.SetSpokenCommands(&processor);

    const std::string result = pipeline.Process("alpha comma beta period");
    CHECK(result == "alpha, beta.");
}

TEST_CASE("llm that keeps sentinels passes them through to expansion") {
    ScriptedLlm llm;
    llm.reply = "alpha LWF_COMMA beta LWF_DOT";
    DictationCleanup cleanup(&llm);
    TextPipeline pipeline(cleanup);
    SpokenCommandProcessor processor;
    processor.SetAggressive(true);
    pipeline.SetSpokenCommands(&processor);

    const std::string result = pipeline.Process("alpha comma beta period");
    CHECK(result == "alpha, beta.");
}

TEST_CASE("text pipeline atomically swaps immutable dictionary and snippet snapshots") {
    DictationCleanup cleanup(nullptr);
    cleanup.SetEnabled(false);
    TextPipeline pipeline(cleanup);

    auto dictionary_v1 = std::make_shared<PersonalDictionary>();
    dictionary_v1->SetWords({});
    dictionary_v1->SetReplacements({{"teh", "the"}});
    auto snippets_v1 = std::make_shared<SnippetStore>();
    snippets_v1->SetEntries({{"sig", "old signature"}});
    // Mid-text expansion needs the "contains" mode; the default mode is
    // "whole" (whole-utterance trigger match), which would leave "sig"
    // unexpanded inside a longer utterance.
    snippets_v1->SetMode("contains");
    pipeline.SetDictionary(dictionary_v1);
    pipeline.SetSnippets(snippets_v1);

    CHECK(pipeline.Process("teh sig") == "the old signature");

    // Simulate SIGHUP: publish brand-new objects rather than mutating objects
    // an in-flight Process() may still be reading.
    auto dictionary_v2 = std::make_shared<PersonalDictionary>();
    dictionary_v2->SetWords({});
    dictionary_v2->SetReplacements({{"teh", "THE"}});
    auto snippets_v2 = std::make_shared<SnippetStore>();
    snippets_v2->SetEntries({{"sig", "new signature"}});
    snippets_v2->SetMode("contains");
    pipeline.SetDictionary(dictionary_v2);
    pipeline.SetSnippets(snippets_v2);

    CHECK(pipeline.Process("teh sig") == "THE new signature");
    // Previously acquired snapshots remain alive and unchanged after swap.
    CHECK(dictionary_v1->Enforce("teh", false) == "the");
    CHECK(snippets_v1->Expand("sig") == "old signature");
}

TEST_CASE("text pipeline snapshot swap is safe while dictations process") {
    DictationCleanup cleanup(nullptr);
    cleanup.SetEnabled(false);
    TextPipeline pipeline(cleanup);

    auto first = std::make_shared<PersonalDictionary>();
    first->SetWords({});
    first->SetReplacements({{"alpha", "one"}});
    auto second = std::make_shared<PersonalDictionary>();
    second->SetWords({});
    second->SetReplacements({{"alpha", "two"}});
    pipeline.SetDictionary(first);

    std::atomic<bool> stop{false};
    std::atomic<int> invalid_results{0};
    std::thread reader([&] {
        while (!stop.load()) {
            const std::string result = pipeline.Process("alpha");
            if (result != "one" && result != "two") {
                invalid_results.fetch_add(1);
            }
        }
    });

    for (int i = 0; i < 250; ++i) {
        pipeline.SetDictionary((i % 2) == 0 ? second : first);
    }
    stop.store(true);
    reader.join();
    CHECK(invalid_results.load() == 0);
}

TEST_CASE("scratch that removes everything before it in this utterance") {
    SpokenCommandProcessor processor;
    processor.SetAggressive(true);
    const std::string sentineled =
        processor.ToSentinels("wrong words scratch that correct words");
    const std::string expanded = processor.ExpandSentinels(sentineled);
    CHECK(expanded == "correct words");
}

TEST_CASE("scratch that at the end empties the utterance") {
    SpokenCommandProcessor processor;
    processor.SetAggressive(true);
    const std::string sentineled =
        processor.ToSentinels("everything wrong scratch that");
    const std::string expanded = processor.ExpandSentinels(sentineled);
    CHECK(expanded.empty());
}

TEST_CASE("sentinel count helper") {
    CHECK(SpokenCommandProcessor::CountSentinels("a LWF_NL b LWF_DOT c") == 2);
    CHECK(SpokenCommandProcessor::CountSentinels("no sentinels") == 0);
}

TEST_CASE("sentinel preservation hint exists for the cleanup prompt") {
    CHECK(SpokenCommandProcessor::SentinelPreservationHint().find("LWF_NL") !=
          std::string::npos);
}
