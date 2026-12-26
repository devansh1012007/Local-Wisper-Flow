#include "core/WhisperText.h"

#include <algorithm>
#include <cstring>

namespace {

const char* const kHallucinationMarkers[] = {
    "[blank_audio]",
    "[silence]",
    "[inaudible]",
    "[noise]",
    "[music]",
    "(music)",
    "(no speech)",
    "(silence)",
    "(inaudible)",
    "(noise)",
    "(blank audio)",
    "(music fades)",
    "(soft music)",
    "(upbeat music)",
    "..."
};

std::string TrimCopy(const std::string& text) {
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

std::string ToLowerAscii(const std::string& text) {
    std::string out = text;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    });
    return out;
}

bool MatchesMarker(const std::string& candidate, const char* marker) {
    return candidate == marker;
}

std::string StripSurroundingBrackets(std::string text) {
    while (!text.empty() && (text.front() == '[' || text.front() == '(' || text.front() == '.' ||
                             text.front() == ' ')) {
        text.erase(0, 1);
    }
    while (!text.empty() && (text.back() == ']' || text.back() == ')' || text.back() == '.' ||
                             text.back() == ' ')) {
        text.pop_back();
    }
    return text;
}

bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool IsSentencePunct(char c) {
    return c == '.' || c == ',' || c == '!' || c == '?' || c == ';' || c == ':';
}

// True when nothing readable is left: no letters, digits or non-ASCII bytes.
bool IsPunctuationOnly(const std::string& text) {
    for (char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') ||
            u >= 0x80) {
            return false;
        }
    }
    return true;
}

// True when the (lowercase, trimmed) text is nothing but known markers
// separated by whitespace, e.g. "[BLANK_AUDIO] [BLANK_AUDIO]" or
// "(music) [silence]". The longest marker wins each step so
// "(music fades)" is not split into "(music)" + "fades)".
bool IsMarkerRun(const std::string& text) {
    std::string rest = TrimCopy(text);
    while (!rest.empty()) {
        std::size_t consumed = 0;
        for (const char* marker : kHallucinationMarkers) {
            const std::size_t len = std::strlen(marker);
            if (len > consumed && rest.compare(0, len, marker) == 0) {
                consumed = len;
            }
        }
        if (consumed == 0) {
            return false;
        }
        rest = TrimCopy(rest.substr(consumed));
    }
    return true;
}

// Erases square-bracket markers wherever they occur (inline, repeated,
// glued) and reports whether any were found; `out` receives the rewritten
// text. Whisper emits those as machine tokens, so they are never user text,
// while parenthesised markers and "..." can be dictated and stay for the
// whole-transcript rules alone. Whitespace around a removal collapses to a
// single space, so "hello [MUSIC] world" becomes "hello world" and a marker
// glued between words keeps them apart; sentence punctuation that trailed
// the marker reattaches to the preceding word. Like IsMarkerRun, the
// longest marker wins each step so overlapping markers stay symmetric.
bool EraseSquareBracketMarkers(const std::string& text, std::string& out) {
    const std::string lower = ToLowerAscii(text);
    out.clear();
    out.reserve(text.size());
    bool erasedAny = false;
    std::size_t i = 0;
    while (i < text.size()) {
        std::size_t consumed = 0;
        for (const char* marker : kHallucinationMarkers) {
            if (marker[0] != '[') {
                continue;
            }
            const std::size_t len = std::strlen(marker);
            if (len > consumed && lower.compare(i, len, marker) == 0) {
                consumed = len;
            }
        }
        if (consumed == 0) {
            out.push_back(text[i]);
            ++i;
            continue;
        }
        erasedAny = true;
        while (!out.empty() && IsSpace(out.back())) {
            out.pop_back();
        }
        i += consumed;
        while (i < text.size() && IsSpace(text[i])) {
            ++i;
        }
        const bool hasLeft = !out.empty();
        const bool hasRight = i < text.size();
        if (hasLeft && hasRight && !IsSentencePunct(text[i])) {
            out.push_back(' ');
        }
    }
    return erasedAny;
}

}  // namespace

namespace WhisperText {

bool IsOnlyHallucination(const std::string& transcript) {
    std::string candidate = ToLowerAscii(TrimCopy(transcript));
    if (candidate.empty() || IsMarkerRun(candidate)) {
        return true;
    }
    for (const char* marker : kHallucinationMarkers) {
        if (MatchesMarker(candidate, marker)) {
            return true;
        }
    }
    candidate = StripSurroundingBrackets(candidate);
    for (const char* marker : kHallucinationMarkers) {
        if (MatchesMarker(candidate, marker)) {
            return true;
        }
    }
    return false;
}

std::string FilterHallucinations(const std::string& transcript) {
    if (IsOnlyHallucination(transcript)) {
        return {};
    }
    std::string stripped;
    if (!EraseSquareBracketMarkers(transcript, stripped)) {
        return TrimCopy(transcript);
    }
    const std::string trimmed = TrimCopy(stripped);
    if (IsPunctuationOnly(trimmed)) {
        return {};
    }
    return trimmed;
}

}  // namespace WhisperText
