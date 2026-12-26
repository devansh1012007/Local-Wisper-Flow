#include <doctest/doctest.h>

#include "core/WhisperText.h"

#include <string>

TEST_CASE("hallucination only transcripts are filtered to empty") {
    CHECK(WhisperText::FilterHallucinations("[BLANK_AUDIO]").empty());
    CHECK(WhisperText::FilterHallucinations("  (music)  ").empty());
    CHECK(WhisperText::FilterHallucinations("[silence]").empty());
    CHECK(WhisperText::FilterHallucinations("...").empty());
    CHECK(WhisperText::FilterHallucinations("").empty());
    CHECK(WhisperText::FilterHallucinations("   ").empty());
    CHECK(WhisperText::FilterHallucinations("(no speech)").empty());
}

TEST_CASE("real speech survives the hallucination filter") {
    CHECK(WhisperText::FilterHallucinations("hello world this is a test") ==
          "hello world this is a test");
    CHECK(WhisperText::FilterHallucinations("  trimmed speech  ") == "trimmed speech");
    CHECK(WhisperText::FilterHallucinations("turn on the music please") ==
          "turn on the music please");
    CHECK(WhisperText::FilterHallucinations("the song had (music) in the title") ==
          "the song had (music) in the title");
}

TEST_CASE("hallucination detection is case insensitive and bracket tolerant") {
    CHECK(WhisperText::IsOnlyHallucination("[blank_audio]"));
    CHECK(WhisperText::IsOnlyHallucination("[Blank_Audio]"));
    CHECK_FALSE(WhisperText::IsOnlyHallucination("music"));
    CHECK_FALSE(WhisperText::IsOnlyHallucination("music was playing"));
    CHECK(WhisperText::IsOnlyHallucination("[Music]"));
}

TEST_CASE("repeated and inline bracket markers are removed") {
    // Issue #43: a run of markers is a hallucination, not user text.
    CHECK(WhisperText::FilterHallucinations("[BLANK_AUDIO] [BLANK_AUDIO]").empty());
    CHECK(WhisperText::FilterHallucinations("(music) [silence]").empty());
    CHECK(WhisperText::FilterHallucinations("... [silence]").empty());
    CHECK(WhisperText::IsOnlyHallucination("[BLANK_AUDIO] [BLANK_AUDIO]"));
    CHECK(WhisperText::IsOnlyHallucination("(music) (no speech)"));
    CHECK_FALSE(WhisperText::IsOnlyHallucination("hello [MUSIC]"));
    // Inline markers keep the real speech around them.
    CHECK(WhisperText::FilterHallucinations("hello [MUSIC] world") == "hello world");
    CHECK(WhisperText::FilterHallucinations("hello [MUSIC]") == "hello");
    CHECK(WhisperText::FilterHallucinations("[noise] hello [noise] world") == "hello world");
    CHECK(WhisperText::FilterHallucinations("hello[BLANK_AUDIO]world") == "hello world");
    CHECK(WhisperText::FilterHallucinations("hello   [MUSIC]   world") == "hello world");
    CHECK(WhisperText::FilterHallucinations("hello [music] world") == "hello world");
    // Mixed marker-plus-speech transcripts: only the speech survives.
    CHECK(WhisperText::FilterHallucinations("Thank you. [BLANK_AUDIO]") == "Thank you.");
    CHECK(WhisperText::FilterHallucinations("[BLANK_AUDIO].").empty());
}

TEST_CASE("bracket stripping leaves dictated text alone") {
    // Bracketed words outside the known marker list are user text.
    CHECK(WhisperText::FilterHallucinations("see [reference] note") == "see [reference] note");
    CHECK(WhisperText::FilterHallucinations("turn on [the] lights") == "turn on [the] lights");
    // Parenthesised markers and "..." are dictatable, so they survive inline
    // (only whole-transcript runs of them count as hallucinations).
    CHECK(WhisperText::FilterHallucinations("hello (music) world") == "hello (music) world");
    CHECK(WhisperText::FilterHallucinations("hello ... world") == "hello ... world");
    CHECK_FALSE(WhisperText::IsOnlyHallucination("hello (music) world"));
    // Punctuation that trailed a removed marker reattaches to the speech.
    CHECK(WhisperText::FilterHallucinations("hello [MUSIC]. world") == "hello. world");
}
