#include <doctest/doctest.h>

#include "os/LinuxProcess.h"
#include "test_env.h"

#include <sys/stat.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// Issue #89: scripts/install_ubuntu_deps.sh selects the ONNX Runtime release
// by the machine's architecture (`uname -m`) - the x64 tarball on x86_64, the
// aarch64 one on aarch64, and nothing at all anywhere else. The selection is
// exercised through the script's dry-run flags (--print-onnx-url /
// --print-onnx-sha: no apt, no sudo, no download, no data dir) with a fake
// `uname` planted on PATH - the harness shape of tests/test_postinst.cpp.
// PATH holds ONLY the fake bin dir: the dry-run must get away with shell
// builtins plus uname, so any new external command on that path fails these
// cases loudly instead of silently depending on the host.
//
// The expected values are written out here on purpose: the pins are the
// contract, and a change to the script's table that does not update this file
// must fail.

namespace {

using lwf::process::Command;
using lwf::process::RunResult;

const std::string kScript = std::string(LWF_SOURCE_DIR) + "/scripts/install_ubuntu_deps.sh";
const std::string kReleaseBase =
    "https://github.com/microsoft/onnxruntime/releases/download/v1.20.1/";
// Pin of record for onnxruntime-linux-x64-1.20.1.tgz (resolved 2026-12-19).
const std::string kX64Sha = "67db4dc1561f1e3fd42e619575c82c601ef89849afc7ea85a003abbac1a1a105";
// Pin of record for onnxruntime-linux-aarch64-1.20.1.tgz (resolved
// 2026-12-28, issue #89).
const std::string kAarch64Sha = "ae4fedbdc8c18d688c01306b4b50c63de3445cdf2dbd720e01a2fa3810b8106a";

std::string ReadFile(const std::string& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    out << content;
    REQUIRE(out.good());
}

std::atomic<int> g_harness_serial{0};

class Harness {
public:
    Harness()
        : base_(std::filesystem::temp_directory_path() /
                ("lwf-" + lwf_test::PidToken() + "-install-deps-arch-" +
                 std::to_string(g_harness_serial.fetch_add(1) + 1))) {
        std::error_code ec;
        std::filesystem::remove_all(base_, ec);
        std::filesystem::create_directories(base_);
        // The fake answers `uname -m` (the only form the script uses) with
        // the architecture under test and refuses any other flag (exit 2),
        // so a regression to `uname -p` / `-i` fails these cases instead of
        // silently passing; `:?` keeps an unset value from silently
        // simulating an empty machine name.
        WriteFile((base_ / "uname").string(),
                  "#!/bin/sh\n[ \"${1:-}\" = \"-m\" ] || exit 2\necho \"${LWF_TEST_UNAME_M:?}\"\n");
        REQUIRE(::chmod((base_ / "uname").c_str(), 0755) == 0);
    }
    ~Harness() {
        std::error_code ec;
        std::filesystem::remove_all(base_, ec);
    }
    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;

    // `sh scripts/install_ubuntu_deps.sh <args...>` on a machine whose
    // `uname -m` reports uname_m.
    RunResult Run(const std::vector<std::string>& args, const std::string& uname_m) const {
        Command command;
        command.executable = "env";
        command.args = {"PATH=" + base_.string(), "LWF_TEST_UNAME_M=" + uname_m, "/bin/sh", kScript};
        command.args.insert(command.args.end(), args.begin(), args.end());
        return lwf::process::Run(command, 15000);
    }

private:
    std::filesystem::path base_;
};

// The dry run prints exactly one value and exits 0.
std::string PrintOrFail(const Harness& h, const char* flag, const char* uname_m) {
    const RunResult result = h.Run({flag}, uname_m);
    REQUIRE(result.launched);
    REQUIRE_FALSE(result.timed_out);
    INFO(flag << " on " << uname_m << " exited " << result.exit_code << ": " << result.output);
    REQUIRE(result.exit_code == 0);
    // A single trailing newline, nothing else on the line.
    REQUIRE(result.output.size() > 1);
    REQUIRE(result.output.back() == '\n');
    REQUIRE(result.output.find('\n', 0) == result.output.size() - 1);
    return result.output.substr(0, result.output.size() - 1);
}

}  // namespace

TEST_CASE("install_ubuntu_deps selects the x64 ONNX Runtime on x86_64") {
    Harness h;
    CHECK(PrintOrFail(h, "--print-onnx-url", "x86_64") == kReleaseBase + "onnxruntime-linux-x64-1.20.1.tgz");
    CHECK(PrintOrFail(h, "--print-onnx-sha", "x86_64") == kX64Sha);
}

TEST_CASE("install_ubuntu_deps selects the aarch64 ONNX Runtime on aarch64") {
    Harness h;
    CHECK(PrintOrFail(h, "--print-onnx-url", "aarch64") ==
          kReleaseBase + "onnxruntime-linux-aarch64-1.20.1.tgz");
    CHECK(PrintOrFail(h, "--print-onnx-sha", "aarch64") == kAarch64Sha);
}

// An architecture without a pinned release must stop the script before any
// step runs (apt included) and say which architecture it saw - never fall
// back to the x64 tarball.
TEST_CASE("install_ubuntu_deps refuses an architecture without a pinned ONNX Runtime") {
    Harness h;
    for (const char* flag : {"--print-onnx-url", "--print-onnx-sha"}) {
        CAPTURE(flag);
        const RunResult result = h.Run({flag}, "armv7l");
        REQUIRE(result.launched);
        REQUIRE_FALSE(result.timed_out);
        CHECK(result.exit_code != 0);
        CHECK(result.output.find("unsupported architecture 'armv7l'") != std::string::npos);
        CHECK(result.output.find("https://") == std::string::npos);
    }
}

// The download itself needs the network and is not exercised here; what IS
// pinned is that it fetches and verifies the arch-selected tarball name, not
// a hard-coded x64 one (the pre-#89 shape). Source-as-text, like
// tests/test_fix_ft.cpp.
TEST_CASE("install_ubuntu_deps names the download after the selected architecture") {
    const std::string script = ReadFile(kScript);
    REQUIRE_FALSE(script.empty());
    CHECK(script.find("ONNXRUNTIME_TARBALL=\"onnxruntime-linux-${ONNXRUNTIME_ARCH}-${ONNXRUNTIME_VERSION}.tgz\"") !=
          std::string::npos);
    CHECK(script.find("tarball=\"$dl/${ONNXRUNTIME_TARBALL}\"") != std::string::npos);
    CHECK(script.find("verify_sha256 \"${tarball}\" \"${ONNXRUNTIME_SHA256}\" \"${ONNXRUNTIME_TARBALL}\"") !=
          std::string::npos);
    CHECK(script.find("onnxruntime-linux-x64-${ONNXRUNTIME_VERSION}") == std::string::npos);
}
