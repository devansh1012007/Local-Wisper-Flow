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
