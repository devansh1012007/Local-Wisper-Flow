// Post-fix wave FT (test-suite hardening) regression pins, 2026-12-21.
//
// W09-2: scripts/fetch_deps.sh and scripts/fetch_deps.ps1 hand-duplicate the
// dependency-pin manifests in two languages. FR-2 (wave 4) was exactly this
// drift class - the .ps1 fetched the tag archive while the .sh fetched the
// commit archive; both scripts were internally consistent, both hash checks
// passed, both CI legs stayed green, while Linux and Windows built different
// grpc trees. No CI leg runs fetch_deps.sh at all, so nothing compared the
// two. This file parses BOTH scripts AS TEXT (the D-9 source-as-text
// convention via LWF_SOURCE_DIR, like tests/test_errors.cpp) and pins:
//   - the grpc tag/commit and llama tag scalars and the default fetch URLs
//     (with those scalars substituted in),
//   - the full name -> sha256 manifest sets: an entry may not exist in only
//     one script, and every shared entry must match EXACTLY (the platforms
//     overlap on every artifact both manifests carry today),
//   - the name|url|target dependency lists,
//   - and that every artifact each script fetches has a manifest pin (the
//     D-7 "nothing enters the build unhashed" property, checked offline).
// Nothing is executed and nothing is downloaded; only the pinned text is
// compared. If a script's layout changes, update the parsers below - the
// point is that neither manifest can silently drift from the other again.

#include <doctest/doctest.h>

#include <cstddef>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

// The .ps1 can carry CRLF line endings on a Windows checkout; strip the CR
// so the anchored parsers below see the same text on both platforms.
std::vector<std::string> SplitLines(const std::string& content) {
    std::vector<std::string> lines;
    std::istringstream stream(content);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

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

// The lines strictly between the line containing `open_marker` and the next
// line equal to `close_line` - the shape both scripts use for their literal
// arrays/hashtables (DEPS=( ... ), WANT_SHA=( ... ), $deps = @( ... ),
// $wantSha = @{ ... }).
std::vector<std::string> BlockLines(const std::string& content, const char* open_marker,
                                     const char* close_line) {
    std::vector<std::string> block;
    bool inside = false;
    for (const std::string& line : SplitLines(content)) {
        if (!inside) {
            if (line.find(open_marker) != std::string::npos) {
                inside = true;
            }
            continue;
        }
        if (line == close_line) {
            return block;
        }
        block.push_back(line);
    }
    return block;  // unterminated block: the parsers below then find no entry
}

std::string ReplaceAll(std::string text, const std::string& from, const std::string& to) {
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
    return text;
}

// Top-level scalar pins. The .sh spells them NAME="value"; the .ps1
// $name = "value" (with spaces, and the URL lines are indented inside the
// env-override if-blocks). Returns "" when the pin is missing - the
// caller's non-empty REQUIRE then fails with the pin's name in the INFO.
// Both spellings are accepted so one helper serves both scripts.
std::string FindPin(const std::string& script, const std::string& assignment) {
    const std::string tight = assignment + "=\"";
    const std::string spaced = assignment + " = \"";
    for (const std::string& line : SplitLines(script)) {
        std::size_t begin = line.find(tight);
        std::string prefix = tight;
        if (begin == std::string::npos) {
            begin = line.find(spaced);
            prefix = spaced;
        }
        if (begin == std::string::npos) {
            continue;
        }
        const std::size_t value = begin + prefix.size();
        const std::size_t close = line.rfind('"');
        if (close != std::string::npos && close > value) {
            return line.substr(value, close - value);
        }
    }
    return "";
}

// The .sh default URL lives on VAR="${VAR:-template}" (env-override
// default): the template is between ":-" and the trailing "}".
std::string ShUrlTemplate(const std::string& script, const char* var) {
    const std::string prefix = std::string(var) + "=\"";
    for (const std::string& line : SplitLines(script)) {
        const std::size_t begin = line.find(prefix);
        if (begin == std::string::npos) {
            continue;
        }
        const std::size_t sep = line.find(":-", begin);
        const std::size_t close = line.rfind("}\"");
        if (sep == std::string::npos || close == std::string::npos ||
            close <= sep + 2) {
            continue;
        }
        return line.substr(sep + 2, close - (sep + 2));
    }
    return "";
}

// The .ps1 default URL lives on the indented $var = "https://..." line
// inside the if (-not ...) block; requiring the quoted https:// form skips
// the $env:VAR assignment lines (which carry no quoted URL).
std::string Ps1UrlTemplate(const std::string& script, const char* var) {
    const std::string prefix = std::string("$") + var + " = \"";
    for (const std::string& line : SplitLines(script)) {
        const std::size_t begin = line.find(prefix);
        if (begin == std::string::npos) {
            continue;
        }
        const std::size_t value = begin + prefix.size();
        const std::size_t close = line.rfind('"');
        if (close != std::string::npos && close > value &&
            line.compare(value, 8, "https://") == 0) {
            return line.substr(value, close - value);
        }
    }
    return "";
}

// fetch_deps.sh WANT_SHA entries: "name|sha256".
std::map<std::string, std::string> ParseShManifest(const std::string& script) {
    const std::regex entry{R"re(^\s*"([^"|]+)\|([0-9a-f]{64})"\s*$)re"};
    std::map<std::string, std::string> manifest;
    for (const std::string& line : BlockLines(script, "WANT_SHA=(", ")")) {
        std::smatch match;
        if (std::regex_match(line, match, entry)) {
            manifest[match[1].str()] = match[2].str();
        }
    }
    return manifest;
}

// fetch_deps.ps1 $wantSha entries: "name" = "sha256";
std::map<std::string, std::string> ParsePs1Manifest(const std::string& script) {
    const std::regex entry{R"re(^\s*"([^"]+)"\s*=\s*"([0-9a-f]{64})"\s*;?\s*$)re"};
    std::map<std::string, std::string> manifest;
    for (const std::string& line : BlockLines(script, "$wantSha", "}")) {
        std::smatch match;
        if (std::regex_match(line, match, entry)) {
            manifest[match[1].str()] = match[2].str();
        }
    }
    return manifest;
}

// fetch_deps.sh DEPS entries: "name|url|target".
std::map<std::string, std::pair<std::string, std::string>> ParseShDeps(
    const std::string& script) {
    const std::regex entry{R"re(^\s*"([^"|]+)\|([^"|]+)\|([^"|]+)"\s*$)re"};
    std::map<std::string, std::pair<std::string, std::string>> deps;
    for (const std::string& line : BlockLines(script, "DEPS=(", ")")) {
        std::smatch match;
        if (std::regex_match(line, match, entry)) {
            deps[match[1].str()] = {match[2].str(), match[3].str()};
        }
    }
    return deps;
}

// fetch_deps.ps1 $deps entries: @{ name = ".."; url = ".."; target = ".." },
std::map<std::string, std::pair<std::string, std::string>> ParsePs1Deps(
    const std::string& script) {
    const std::regex entry{
        R"re(^\s*@\{\s*name\s*=\s*"([^"]+)"\s*;\s*url\s*=\s*"([^"]+)"\s*;\s*target\s*=\s*"([^"]+)"\s*\},?\s*$)re"};
    std::map<std::string, std::pair<std::string, std::string>> deps;
    for (const std::string& line : BlockLines(script, "$deps", ")")) {
        std::smatch match;
        if (std::regex_match(line, match, entry)) {
            deps[match[1].str()] = {match[2].str(), match[3].str()};
        }
    }
    return deps;
}

}  // namespace

TEST_CASE("fetch_deps .sh and .ps1 pin the same grpc and llama revisions (W09-2)") {
    const std::string sh = ReadSourceFile("scripts/fetch_deps.sh");
    const std::string ps1 = ReadSourceFile("scripts/fetch_deps.ps1");

    // Scalar pins: a bump that touches only one script must fail here.
    const std::string sh_grpc_tag = FindPin(sh, "GRPC_TAG");
    const std::string sh_grpc_commit = FindPin(sh, "GRPC_COMMIT");
    const std::string sh_llama_tag = FindPin(sh, "LLAMA_TAG");
    const std::string ps1_grpc_tag = FindPin(ps1, "$grpcTag");
    const std::string ps1_grpc_commit = FindPin(ps1, "$grpcCommit");
    const std::string ps1_llama_tag = FindPin(ps1, "$llamaTag");
    INFO("GRPC_TAG(.sh)=", sh_grpc_tag, " $grpcTag(.ps1)=", ps1_grpc_tag);
    REQUIRE_FALSE(sh_grpc_tag.empty());
    REQUIRE_FALSE(ps1_grpc_tag.empty());
    CHECK(sh_grpc_tag == ps1_grpc_tag);
    INFO("GRPC_COMMIT(.sh)=", sh_grpc_commit, " $grpcCommit(.ps1)=", ps1_grpc_commit);
    REQUIRE_FALSE(sh_grpc_commit.empty());
    REQUIRE_FALSE(ps1_grpc_commit.empty());
    CHECK(sh_grpc_commit == ps1_grpc_commit);
    INFO("LLAMA_TAG(.sh)=", sh_llama_tag, " $llamaTag(.ps1)=", ps1_llama_tag);
    REQUIRE_FALSE(sh_llama_tag.empty());
    REQUIRE_FALSE(ps1_llama_tag.empty());
    CHECK(sh_llama_tag == ps1_llama_tag);

    // Default URLs with the scalars substituted in: the FR-2 shape (tag
    // archive on one platform, commit archive on the other) must never
    // diverge again.
    const std::string sh_grpc_url = ReplaceAll(ShUrlTemplate(sh, "GRPC_URL"),
                                               "${GRPC_COMMIT}", sh_grpc_commit);
    const std::string ps1_grpc_url =
        ReplaceAll(Ps1UrlTemplate(ps1, "grpcUrl"), "$grpcCommit", sh_grpc_commit);
    INFO("grpc url(.sh)=", sh_grpc_url, " grpc url(.ps1)=", ps1_grpc_url);
    REQUIRE_FALSE(sh_grpc_url.empty());
    REQUIRE_FALSE(ps1_grpc_url.empty());
    CHECK(sh_grpc_url == ps1_grpc_url);

    const std::string sh_llama_url = ReplaceAll(ShUrlTemplate(sh, "LLAMA_URL"),
                                                "${LLAMA_TAG}", sh_llama_tag);
    const std::string ps1_llama_url =
        ReplaceAll(Ps1UrlTemplate(ps1, "llamaUrl"), "$llamaTag", sh_llama_tag);
    INFO("llama url(.sh)=", sh_llama_url, " llama url(.ps1)=", ps1_llama_url);
    REQUIRE_FALSE(sh_llama_url.empty());
    REQUIRE_FALSE(ps1_llama_url.empty());
    CHECK(sh_llama_url == ps1_llama_url);
}

TEST_CASE("fetch_deps .sh and .ps1 manifests pin identical name|sha256 sets (W09-2)") {
    const std::string sh = ReadSourceFile("scripts/fetch_deps.sh");
    const std::string ps1 = ReadSourceFile("scripts/fetch_deps.ps1");
    const std::map<std::string, std::string> sh_manifest = ParseShManifest(sh);
    const std::map<std::string, std::string> ps1_manifest = ParsePs1Manifest(ps1);
    REQUIRE_FALSE(sh_manifest.empty());
    REQUIRE_FALSE(ps1_manifest.empty());

    // Every .sh pin must have a .ps1 counterpart with the SAME hash: the
    // platforms overlap on every artifact in the manifest today, so an
    // entry that exists in only one script is drift, not a platform split.
    for (const auto& [name, sha] : sh_manifest) {
        INFO("artifact=", name, " sha256(.sh)=", sha);
        REQUIRE(ps1_manifest.count(name) == 1);
        CHECK(ps1_manifest.at(name) == sha);
    }
    // And no pin may exist only in the .ps1 either.
    for (const auto& [name, sha] : ps1_manifest) {
        INFO("artifact=", name, " sha256(.ps1)=", sha);
        REQUIRE(sh_manifest.count(name) == 1);
    }
    CHECK(sh_manifest.size() == ps1_manifest.size());

    // Offline D-7: every artifact each script fetches must carry a pin -
    // the two extra fetches are llama-<tag> and grpc-<tag>; the DEPS lists
    // are compared in their own case below.
    const std::string llama_tag = FindPin(sh, "LLAMA_TAG");
    const std::string grpc_tag = FindPin(sh, "GRPC_TAG");
    REQUIRE_FALSE(llama_tag.empty());
    REQUIRE_FALSE(grpc_tag.empty());
    const std::vector<std::string> fetched = {"llama-" + llama_tag + ".tar.gz",
                                              "grpc-" + grpc_tag + ".tar.gz"};
    for (const std::string& name : fetched) {
        INFO("fetched artifact=", name);
        CHECK(sh_manifest.count(name) == 1);
        CHECK(ps1_manifest.count(name) == 1);
    }
    for (const auto& [name, url_target] : ParseShDeps(sh)) {
        INFO("deps artifact=", name);
        CHECK(sh_manifest.count(name) == 1);
    }
    for (const auto& [name, url_target] : ParsePs1Deps(ps1)) {
        INFO("deps artifact=", name);
        CHECK(ps1_manifest.count(name) == 1);
    }
}

TEST_CASE("fetch_deps .sh and .ps1 dependency lists agree on name|url|target (W09-2)") {
    const std::string sh = ReadSourceFile("scripts/fetch_deps.sh");
    const std::string ps1 = ReadSourceFile("scripts/fetch_deps.ps1");
    const std::map<std::string, std::pair<std::string, std::string>> sh_deps = ParseShDeps(sh);
    const std::map<std::string, std::pair<std::string, std::string>> ps1_deps =
        ParsePs1Deps(ps1);
    REQUIRE_FALSE(sh_deps.empty());
    REQUIRE_FALSE(ps1_deps.empty());

    for (const auto& [name, url_target] : sh_deps) {
        INFO("dep=", name, " url(.sh)=", url_target.first);
        REQUIRE(ps1_deps.count(name) == 1);
        CHECK(ps1_deps.at(name).first == url_target.first);    // url
        CHECK(ps1_deps.at(name).second == url_target.second);  // third_party target
    }
    for (const auto& [name, url_target] : ps1_deps) {
        INFO("dep=", name, " url(.ps1)=", url_target.first);
        REQUIRE(sh_deps.count(name) == 1);
    }
    CHECK(sh_deps.size() == ps1_deps.size());
}
