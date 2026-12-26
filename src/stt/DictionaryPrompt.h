#pragma once

#include "core/PersonalDictionary.h"

#include <cstddef>
#include <string>

// Issue #24: the personal dictionary never reached local whisper. Cloud
// providers have always received Words() as keyterms, but
// LocalWhisperProvider::SetPromptPrefix had no caller, so a local
// transcription only ever saw the dictionary after the fact (the Enforce
// replacement pass in TextPipeline) - never as decoding bias during
// whisper_full itself.
//
// This header is the portable, unit-testable half of the fix: it renders the
// bounded initial-prompt prefix from the dictionary's words. The FULL-build
// wiring consumes it (src/main.cpp calls LocalWhisperProvider::
// SetPromptPrefix with this prefix at startup, on the Linux SIGHUP reload
// and on the Windows ApplySettings rebuild); it compiles in every build so
// lwf_tests can pin the bound, the rendering and the empty case without a
// whisper model.
//
// The bound: LocalWhisperProvider::TranscribeWithPrompt merges this prefix
// with the E1 rolling context under its 600-char cap, and the merge keeps the
// prefix while trimming words off the FRONT of the context until the pair
// fits - so a prefix near 600 chars would starve the rolling context to
// zero. 200 leaves at least 400 chars of context inside the cap.
inline constexpr std::size_t kPromptPrefixCapChars = 200;

// PersonalDictionary::InitialPrompt renders "Glossary: w1, w2, ..." capped at
// the given bound (whole words only, least-recent words dropped first); this
// seam exists so the bound the local wiring uses is named once, in a header
// every build compiles, instead of living as a literal in the two
// platform-specific main.cpp blocks.
inline std::string DictionaryPromptPrefix(const PersonalDictionary& dictionary) {
    return dictionary.InitialPrompt(kPromptPrefixCapChars);
}
