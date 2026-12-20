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

namespace lwf_test {

inline std::string TempPath(const std::string& file_name) {
    return (std::filesystem::temp_directory_path() / file_name).string();
}

inline std::string TempDirRoot() {
    return std::filesystem::temp_directory_path().string();
}

}
