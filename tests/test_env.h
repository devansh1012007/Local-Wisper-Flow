#pragma once

// kink 9 (2026-12-19): the test suite must build under MSVC (windows-2022 CI
// leg) as well as GCC. setenv/unsetenv are POSIX-only; MSVC offers _putenv.
// The Windows unset idiom is _putenv("NAME=") (empty value removes the
// variable). Every test that used setenv/unsetenv now calls these helpers.

#include <cstdlib>
#include <string>

namespace lwf_test {

inline void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv((std::string(name) + "=" + value).c_str());
#else
    ::setenv(name, value, 1);
#endif
}

inline void UnsetEnv(const char* name) {
#ifdef _WIN32
    _putenv((std::string(name) + "=").c_str());
#else
    ::unsetenv(name);
#endif
}

}

// kink 9: no hardcoded "/tmp/..." in tests - MSVC runners have no such
// directory (it resolves to a non-existent drive-root folder on Windows).
// Everything derives from std::filesystem::temp_directory_path().
#include <filesystem>

// W09-3 (post-fix review 2026-12-21): every fixture path must be pid-scoped
// so two concurrent lwf_tests runs on one machine (CI + a TSan job, or two
// checkouts) cannot collide on or delete each other's fixed-name paths - the
// same convention as the FakePath pattern in tests/test_linux_notifier.cpp
// and ScratchDir in tests/test_linux_downloader.cpp. MSVC offers _getpid(),
// POSIX getpid().
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace lwf_test {

inline std::string PidToken() {
#ifdef _WIN32
    return std::to_string(_getpid());
#else
    return std::to_string(::getpid());
#endif
}

// W09-3: the returned name is pid-scoped but stable within a process, so a
// test may compute TempPath(name) twice (or derive path + ".bak" style
// siblings) and still address the same file.
inline std::string TempPath(const std::string& file_name) {
    return (std::filesystem::temp_directory_path() /
            ("lwf-" + PidToken() + "-" + file_name))
        .string();
}

inline std::string TempDirRoot() {
    return std::filesystem::temp_directory_path().string();
}

}
