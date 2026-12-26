#include "core/WhisperText.h"

#include <algorithm>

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

// Removes square-bracket markers wherever they appear. Parenthesised words stay
// when mixed with speech, because people do dictate them.
std::string EraseBracketMarkers(std::string text) {
    for (const char* marker : kHallucinationMarkers) {
        if (marker[0] != '[') {
            continue;
        }
        const std::string needle(marker);
        std::size_t at = ToLowerAscii(text).find(needle);
        while (at != std::string::npos) {
            std::size_t begin = at;
            std::size_t end = at + needle.size();
            // Take one neighbouring space so no double space is left behind.
            if (begin > 0 && text[begin - 1] == ' ') {
                --begin;
            } else if (end < text.size() && text[end] == ' ') {
                ++end;
            }
            text.erase(begin, end - begin);
            at = ToLowerAscii(text).find(needle);
        }
    }
    return text;
}

// True when the text is nothing but a run of known markers.
bool IsMarkerRun(std::string text) {
    while (!text.empty()) {
        bool matched = false;
        for (const char* marker : kHallucinationMarkers) {
            const std::string needle(marker);
            if (text.compare(0, needle.size(), needle) == 0) {
                text = TrimCopy(text.substr(needle.size()));
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }
    return true;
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
    return TrimCopy(EraseBracketMarkers(transcript));
}

}  // namespace WhisperText
