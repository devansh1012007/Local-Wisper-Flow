#include "os/LinuxAudioDevices.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace lwf::linuxaudio {

namespace {

std::string Trim(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])) != 0) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])) != 0) {
        --end;
    }
    return s.substr(start, end - start);
}

bool EndsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool StartsWith(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

void AppendUnique(std::vector<std::string>& out, std::set<std::string>& seen,
                  const std::string& value) {
    if (value.empty()) {
        return;
    }
    if (seen.insert(value).second) {
        out.push_back(value);
    }
}

// Strips ASCII and UTF-8 box-drawing tree prefixes emitted by `wpctl status`
// (spaces, tabs, '|', '`', '-', UTF-8 U+2500..U+257F box-drawing chars).
std::string StripWpctlTreePrefix(const std::string& line) {
    std::size_t i = 0;
    while (i < line.size()) {
        const unsigned char c = static_cast<unsigned char>(line[i]);
        if (c == ' ' || c == '\t' || c == '|' || c == '`' || c == '-') {
            ++i;
            continue;
        }
        // UTF-8 box-drawing characters U+2500..U+257F encode as E2 94 80..E2 95 BF.
        if (c == 0xE2 && i + 2 < line.size()) {
            const unsigned char b1 = static_cast<unsigned char>(line[i + 1]);
            if (b1 == 0x94 || b1 == 0x95) {
                i += 3;
                continue;
            }
        }
        break;
    }
    return Trim(line.substr(i));
}

}  // namespace

std::vector<std::string> ParsePactlSourcesOutput(const std::string& output) {
    std::vector<std::string> devices;
    std::set<std::string> seen;

    bool in_source = false;
    std::string current_name;
    std::string current_desc;

    auto flush_source = [&]() {
        if (!in_source) {
            return;
        }
        const bool is_monitor = EndsWith(current_name, ".monitor") ||
                                StartsWith(current_desc, "Monitor of ");
        if (!is_monitor) {
            const std::string& chosen = !current_desc.empty() ? current_desc : current_name;
            AppendUnique(devices, seen, chosen);
        }
        current_name.clear();
        current_desc.clear();
    };

    std::istringstream stream(output);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string trimmed = Trim(line);
        if (StartsWith(trimmed, "Source #")) {
            flush_source();
            in_source = true;
            continue;
        }
        if (!in_source) {
            continue;
        }
        if (StartsWith(trimmed, "Name:")) {
            current_name = Trim(trimmed.substr(5));
        } else if (StartsWith(trimmed, "Description:")) {
            current_desc = Trim(trimmed.substr(12));
        }
    }
    flush_source();
    return devices;
}

std::vector<std::string> ParseWpctlStatusOutput(const std::string& output) {
    std::vector<std::string> devices;
    std::set<std::string> seen;

    bool in_audio = false;
    bool in_sources = false;

    std::istringstream stream(output);
    std::string line;
    while (std::getline(stream, line)) {
        // Top-level sections start at column 0 without leading whitespace or tree glyphs.
        if (!line.empty() && std::isalpha(static_cast<unsigned char>(line[0])) != 0) {
            const std::string top = Trim(line);
            in_audio = (top == "Audio");
            in_sources = false;
            continue;
        }
        if (!in_audio) {
            continue;
        }
        const std::string cleaned = StripWpctlTreePrefix(line);
        if (cleaned.empty()) {
            in_sources = false;
            continue;
        }
        if (cleaned == "Sources:") {
            in_sources = true;
            continue;
        }
        // Any other subsection header ending with ':' leaves Sources:.
        if (cleaned.back() == ':') {
            in_sources = false;
            continue;
        }
        if (!in_sources) {
            continue;
        }
        std::string entry = cleaned;
        if (!entry.empty() && entry[0] == '*') {
            entry = Trim(entry.substr(1));
        }
        // Expect "<id>. <name> [vol: ...]"
        std::size_t pos = 0;
        while (pos < entry.size() && std::isdigit(static_cast<unsigned char>(entry[pos])) != 0) {
            ++pos;
        }
        if (pos == 0 || pos >= entry.size() || entry[pos] != '.') {
            continue;
        }
        entry = Trim(entry.substr(pos + 1));
        // Strip trailing "[vol: ...]" or "[...]" metadata bracket.
        const std::size_t bracket = entry.rfind('[');
        if (bracket != std::string::npos && entry.back() == ']') {
            entry = Trim(entry.substr(0, bracket));
        }
        if (StartsWith(entry, "Monitor of ")) {
            continue;
        }
        AppendUnique(devices, seen, entry);
    }
    return devices;
}

std::vector<std::string> ParseArecordOutput(const std::string& output) {
    std::vector<std::string> devices;
    std::set<std::string> seen;

    std::istringstream stream(output);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string trimmed = Trim(line);
        if (!StartsWith(trimmed, "card ")) {
            continue;
        }
        // Format: card N: Short [Card Name], device M: Sub [Device Name]
        const std::size_t b1_open = trimmed.find('[');
        const std::size_t b1_close = b1_open != std::string::npos ? trimmed.find(']', b1_open + 1)
                                                                  : std::string::npos;
        if (b1_open == std::string::npos || b1_close == std::string::npos) {
            continue;
        }
        const std::string card_name = Trim(trimmed.substr(b1_open + 1, b1_close - b1_open - 1));
        std::string dev_name;
        const std::size_t b2_open = trimmed.find('[', b1_close + 1);
        const std::size_t b2_close = b2_open != std::string::npos ? trimmed.find(']', b2_open + 1)
                                                                  : std::string::npos;
        if (b2_open != std::string::npos && b2_close != std::string::npos) {
            dev_name = Trim(trimmed.substr(b2_open + 1, b2_close - b2_open - 1));
        }
        if (card_name.empty() && dev_name.empty()) {
            continue;
        }
        if (dev_name.empty() || dev_name == card_name) {
            AppendUnique(devices, seen, card_name);
        } else if (card_name.empty()) {
            AppendUnique(devices, seen, dev_name);
        } else {
            AppendUnique(devices, seen, card_name + ": " + dev_name);
        }
    }
    return devices;
}

std::vector<std::string> EnumerateLinuxCaptureDevices(lwf::process::Runner runner,
                                                      int timeout_ms) {
    if (!runner) {
        return {};
    }
    const auto try_cmd = [&](const char* exe, std::vector<std::string> args,
                             std::vector<std::string> (*parser)(const std::string&))
        -> std::vector<std::string> {
        const lwf::process::RunResult r =
            runner(lwf::process::Command{exe, std::move(args)}, "", timeout_ms);
        if (!r.launched || r.timed_out || r.exit_code != 0) {
            return {};
        }
        return parser(r.output);
    };

    if (auto devs = try_cmd("pactl", {"list", "sources"}, &ParsePactlSourcesOutput);
        !devs.empty()) {
        return devs;
    }
    if (auto devs = try_cmd("wpctl", {"status"}, &ParseWpctlStatusOutput); !devs.empty()) {
        return devs;
    }
    return try_cmd("arecord", {"-l"}, &ParseArecordOutput);
}

}  // namespace lwf::linuxaudio
