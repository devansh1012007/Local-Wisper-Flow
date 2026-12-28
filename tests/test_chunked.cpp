#include "Fakes.h"

#include "core/InjectorDecorators.h"

#include <doctest/doctest.h>
#include <string>
#include <vector>

namespace {

using namespace lwf_test;

bool IsSeparator(char c) {
    return c == ' ' || c == '\n' || c == '\t' || c == '\r';
}

// R23-2: for word-separated input, assert that chunking is lossless and
// that every chunk boundary lands between words: no injected part may
// start mid-word (the byte before its start must be a separator, or it
// starts at position 0 - which also means the previous part ended on a
// separator, not mid-word) and no part may exceed the configured cap.
// Inputs with unbreakable runs have no word boundaries and must not use
// this helper (see the hard-cut case below).
void CheckChunkBoundaries(const std::string& text,
                          const std::vector<std::string>& parts,
                          std::size_t max_chunk_chars) {
    std::size_t offset = 0;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const std::string& part = parts[i];
        REQUIRE(offset + part.size() <= text.size());
        const bool starts_on_word_boundary = offset == 0 || IsSeparator(text[offset - 1]);
        INFO("part ", i, " starts mid-word at offset ", offset);
        CHECK(starts_on_word_boundary);
        INFO("part ", i, " exceeds the chunk cap");
        CHECK(part.size() <= max_chunk_chars);
        offset += part.size();
    }
    CHECK(offset == text.size());
}

}  // namespace

TEST_CASE("short text goes through as one chunk") {
    RecordingInjector inner;
    ChunkedInjector chunked(inner);
    chunked.InjectText("hello world");
    REQUIRE(inner.injected.size() == 1);
    CHECK(inner.injected[0] == "hello world");
}

TEST_CASE("long text splits at word boundaries") {
    RecordingInjector inner;
    ChunkedInjector chunked(inner, 32);
    std::string text;
    for (int i = 0; i < 20; ++i) {
        text += "word" + std::to_string(i) + " ";
    }
    chunked.InjectText(text);

    REQUIRE(inner.injected.size() > 1);
    std::string joined;
    for (const std::string& part : inner.injected) {
        joined += part;
    }
    CHECK(joined == text);
    CheckChunkBoundaries(text, inner.injected, 32);
}

TEST_CASE("no word is cut in half across chunks") {
    RecordingInjector inner;
    ChunkedInjector chunked(inner, 16);
    const std::string text = "alpha beta gamma delta epsilon zeta eta theta iota kappa";
    chunked.InjectText(text);

    // Reconstruct first: the concatenation of all injected parts must
    // rebuild the original text exactly (R23-2 replaces the old
    // near-vacuous `part.front() != 'a' || part == "alpha "` spot check).
    std::string joined;
    for (const std::string& part : inner.injected) {
        joined += part;
    }
    REQUIRE(inner.injected.size() > 1);
    CHECK(joined == text);
    CheckChunkBoundaries(text, inner.injected, 16);
}

TEST_CASE("very long unbreakable run is cut hard") {
    RecordingInjector inner;
    ChunkedInjector chunked(inner, 8);
    chunked.InjectText(std::string(50, 'x'));
    REQUIRE(inner.injected.size() == 7);
    CHECK(inner.injected.front().size() == 8);
}

TEST_CASE("chunked injector preserves clipboard-only outcome") {
    RecordingInjector inner;
    inner.outcome = InjectionOutcome::ClipboardOnly;
    ChunkedInjector chunked(inner, 8);
    chunked.InjectText("first second third fourth");

    REQUIRE(inner.injected.size() > 1);
    CHECK(chunked.LastOutcome() == InjectionOutcome::ClipboardOnly);
}

TEST_CASE("newlines act as break points") {
    RecordingInjector inner;
    ChunkedInjector chunked(inner, 12);
    const std::string text = "first line\nsecond line\nthird line";
    chunked.InjectText(text);
    std::string joined;
    for (const std::string& part : inner.injected) {
        joined += part;
    }
    CHECK(joined == text);
    CHECK(inner.injected.size() == 3);
}
