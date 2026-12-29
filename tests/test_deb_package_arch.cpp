#include <doctest/doctest.h>

#include "os/LinuxProcess.h"
#include "test_env.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// Issue #89: the .deb's architecture and file name follow the architecture the
// binaries are built for. cmake/DebianPackageArch.cmake maps
// CMAKE_SYSTEM_PROCESSOR to the Debian name (x86_64/amd64 -> amd64,
// aarch64/arm64 -> arm64) and fails the configure on anything else, so a
// mislabelled package can never be produced. That function is exercised
// here through `cmake -P` with the very cmake that configured this build
// (LWF_CMAKE_COMMAND): the probe script sets CMAKE_SYSTEM_PROCESSOR to the
// value under test, includes the real helper and prints the result - the same
// call CMakeLists.txt's CPack block makes. The probe needs no project
// configure, no network and no build directory.
//
// A real cross-arch configure cannot be driven from here (a native build
// always reports the host's uname -m), so the wiring of the result into the
// CPack variables is pinned textually below, and the end-to-end package name
// on x86_64 is checked in docs/agent-ops/20261228-issue89/evidence.txt.

namespace {

using lwf::process::Command;
using lwf::process::RunResult;

const std::string kHelper = std::string(LWF_SOURCE_DIR) + "/cmake/DebianPackageArch.cmake";
const std::string kCMakeLists = std::string(LWF_SOURCE_DIR) + "/CMakeLists.txt";

std::string ReadFile(const std::string& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    out << content;
    REQUIRE(out.good());
}

std::atomic<int> g_probe_serial{0};

class Probe {
public:
    Probe()
        : dir_(std::filesystem::temp_directory_path() /
               ("lwf-" + lwf_test::PidToken() + "-deb-package-arch-" +
                std::to_string(g_probe_serial.fetch_add(1) + 1))) {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        std::filesystem::create_directories(dir_);
        WriteFile(Script().string(),
                  "set(CMAKE_SYSTEM_PROCESSOR \"${LWF_TEST_SYSTEM_PROCESSOR}\")\n"
                  "include(\"${LWF_TEST_DEBIAN_ARCH_HELPER}\")\n"
                  "lwf_debian_package_arch(arch \"${CMAKE_SYSTEM_PROCESSOR}\")\n"
                  "message(STATUS \"LWF_DEBIAN_ARCH=${arch}\")\n");
    }
    ~Probe() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    Probe(const Probe&) = delete;
    Probe& operator=(const Probe&) = delete;

    // Runs the helper for one CMAKE_SYSTEM_PROCESSOR value.
    RunResult Run(const std::string& processor) const {
        Command command;
        command.executable = LWF_CMAKE_COMMAND;
        command.args = {"-DLWF_TEST_SYSTEM_PROCESSOR=" + processor,
                        "-DLWF_TEST_DEBIAN_ARCH_HELPER=" + kHelper, "-P", Script().string()};
        return lwf::process::Run(command, 15000);
    }

private:
    std::filesystem::path Script() const { return dir_ / "probe.cmake"; }
    std::filesystem::path dir_;
};

// The helper's answer for a supported processor, or a failure with the
// whole cmake output when it did not answer.
std::string ArchFor(const Probe& probe, const std::string& processor) {
    const RunResult result = probe.Run(processor);
    REQUIRE(result.launched);
    REQUIRE_FALSE(result.timed_out);
    INFO("CMAKE_SYSTEM_PROCESSOR=" << processor << " exited " << result.exit_code << ":\n"
                                   << result.output);
    REQUIRE(result.exit_code == 0);
    const std::string marker = "LWF_DEBIAN_ARCH=";
    const std::size_t at = result.output.find(marker);
    REQUIRE(at != std::string::npos);
    std::string arch = result.output.substr(at + marker.size());
    arch.resize(arch.find('\n'));
    return arch;
}

}  // namespace

TEST_CASE("deb package arch maps the supported build architectures to Debian names") {
    Probe probe;
    CHECK(ArchFor(probe, "x86_64") == "amd64");
    CHECK(ArchFor(probe, "amd64") == "amd64");
    CHECK(ArchFor(probe, "aarch64") == "arm64");
    CHECK(ArchFor(probe, "arm64") == "arm64");
}

// Anything else must fail the configure, naming the processor it saw - a
// package for an architecture nobody pinned must never be built quietly.
TEST_CASE("deb package arch fails the configure on an unsupported architecture") {
    Probe probe;
    for (const char* processor : {"armv7l", "i686", "riscv64", "ppc64le", "s390x", ""}) {
        CAPTURE(processor);
        const RunResult result = probe.Run(processor);
        REQUIRE(result.launched);
        REQUIRE_FALSE(result.timed_out);
        CHECK(result.exit_code != 0);
        CHECK(result.output.find(std::string("Unsupported CMAKE_SYSTEM_PROCESSOR '") + processor + "'") !=
              std::string::npos);
        CHECK(result.output.find("LWF_DEBIAN_ARCH=") == std::string::npos);
    }
}

// The CPack block must consume the helper's answer for the package file name
// and the Architecture field alike - a hard-coded "amd64" anywhere in that
// block would reintroduce the mislabel the helper exists to prevent.
TEST_CASE("CMakeLists derives the .deb file name and architecture from the build target") {
    const std::string lists = ReadFile(kCMakeLists);
    REQUIRE_FALSE(lists.empty());
    CHECK(lists.find("lwf_debian_package_arch(LWF_DEBIAN_ARCH \"${CMAKE_SYSTEM_PROCESSOR}\")") !=
          std::string::npos);
    CHECK(lists.find("set(CPACK_PACKAGE_FILE_NAME \"${CPACK_PACKAGE_NAME}_${PROJECT_VERSION}_${LWF_DEBIAN_ARCH}\")") !=
          std::string::npos);
    CHECK(lists.find("set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE \"${LWF_DEBIAN_ARCH}\")") !=
          std::string::npos);
    CHECK(lists.find("set(CPACK_SYSTEM_NAME \"${LWF_DEBIAN_ARCH}\")") != std::string::npos);
    CHECK(lists.find("_amd64\")") == std::string::npos);
    CHECK(lists.find("CPACK_DEBIAN_PACKAGE_ARCHITECTURE \"amd64\"") == std::string::npos);
}
