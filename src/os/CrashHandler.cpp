#include "os/CrashHandler.h"

#include "core/AppVersion.h"
#include "core/CrashReporter.h"

#include <atomic>
#include <cstdio>
#include <string>

#ifdef _WIN32

#include <windows.h>

namespace {

std::string* g_logs_dir = nullptr;
const std::atomic<int>* g_fsm_state = nullptr;

std::string DescribeExceptionCode(std::uint32_t code) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", code);
    return buffer;
}

std::string FsmStateString() {
    if (g_fsm_state == nullptr) {
        return "unknown";
    }
    return std::to_string(g_fsm_state->load(std::memory_order_relaxed));
}

LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* info) {
    const std::uint32_t code = info != nullptr && info->ExceptionRecord != nullptr
                                   ? info->ExceptionRecord->ExceptionCode
                                   : 0u;
    lwf::CrashReporter::WriteCrashReport(*g_logs_dir, DescribeExceptionCode(code),
                                         FsmStateString(), "");
    return EXCEPTION_EXECUTE_HANDLER;
}

}

namespace lwf {

void CrashHandler::Install(const std::string& logs_dir, const std::atomic<int>* fsm_state) {
    static std::string logs_dir_storage;
    logs_dir_storage = logs_dir;
    g_logs_dir = &logs_dir_storage;
    g_fsm_state = fsm_state;
    SetUnhandledExceptionFilter(&UnhandledFilter);
}

}

#else

// POSIX daemon crash handling: a sigaction handler for the fatal signals
// that writes the same crash-<ms>.txt marker the Windows filter produces,
// using only async-signal-safe calls (open/write/close/clock_gettime).
// The next daemon start surfaces it through CrashReporter::FindUnseenCrash.

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstring>

namespace {

char g_logs_dir[512] = {0};
const std::atomic<int>* g_fsm_state = nullptr;

// P0-4 (audit H3): every helper takes the buffer capacity explicitly - the
// audited code compared length against sizeof(char*) inside AppendText (7
// usable bytes on x86_64), left AppendDigits unbounded, never NUL-terminated
// the path, and passed an uninitialized char[600] to open(), so the crash
// marker was effectively never created.
void AppendDigits(char* buffer, std::size_t& length, std::size_t capacity, long long value) {
    // Negative values keep their sign (the fsm_state -1 sentinel) instead of
    // silently clamping to "0", which would read as a real state id.
    const bool negative = value < 0;
    unsigned long long magnitude =
        negative ? 0ull - static_cast<unsigned long long>(value)
                 : static_cast<unsigned long long>(value);
    char digits[24];
    int count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (magnitude % 10));
        magnitude /= 10;
    } while (magnitude > 0 && count < 24);
    if (length < capacity) {
        if (negative) {
            buffer[length++] = '-';
        }
        while (count > 0 && length < capacity) {
            buffer[length++] = digits[--count];
        }
    }
}

void AppendText(char* buffer, std::size_t& length, std::size_t capacity, const char* text) {
    while (*text != '\0' && length < capacity) {
        buffer[length++] = *text++;
    }
}

extern "C" void FatalSignalHandler(int signal_number, siginfo_t* info, void*) {
    char path[600];
    std::size_t path_length = 0;
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    const long long stamp_ms =
        static_cast<long long>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
    // P0-4: cap the directory copy so the "/crash-<digits>.txt" suffix and
    // the NUL terminator always fit - a too-long data directory truncates
    // the directory, never the marker name (spec Step 4.2).
    const std::size_t kSuffixReserve = 7 + 24 + 4 + 1;
    AppendText(path, path_length, sizeof(path) - kSuffixReserve, g_logs_dir);
    AppendText(path, path_length, sizeof(path) - 1, "/crash-");
    AppendDigits(path, path_length, sizeof(path) - 1, stamp_ms);
    AppendText(path, path_length, sizeof(path) - 1, ".txt");
    path[path_length] = '\0';

    char body[512];
    std::size_t body_length = 0;
    AppendText(body, body_length, sizeof(body) - 1, "app: Local Wisper Flow\nexception: signal ");
    AppendDigits(body, body_length, sizeof(body) - 1, signal_number);
    AppendText(body, body_length, sizeof(body) - 1, "\nfsm_state: ");
    AppendDigits(body, body_length, sizeof(body) - 1,
                 g_fsm_state != nullptr ? g_fsm_state->load(std::memory_order_relaxed) : -1);
    AppendText(body, body_length, sizeof(body) - 1, "\naddress: ");
    AppendDigits(body, body_length, sizeof(body) - 1,
                  reinterpret_cast<long long>(info != nullptr ? info->si_addr : nullptr));
    AppendText(body, body_length, sizeof(body) - 1, "\n");

    // P1-9 (audit M5): crash reports carry the log tail - created private
    // (0600, further masked by umask). Async-signal-safe: mode at creation.
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        ssize_t ignored = ::write(fd, body, body_length);
        (void)ignored;
        ::close(fd);
    }
    ::_exit(128 + signal_number);
}

}  // namespace

namespace lwf {

void CrashHandler::Install(const std::string& logs_dir, const std::atomic<int>* fsm_state) {
    std::strncpy(g_logs_dir, logs_dir.c_str(), sizeof(g_logs_dir) - 1);
    g_fsm_state = fsm_state;

    struct sigaction action{};
    action.sa_sigaction = &FatalSignalHandler;
    action.sa_flags = SA_SIGINFO | SA_RESETHAND;
    ::sigemptyset(&action.sa_mask);
    const int signals[] = {SIGSEGV, SIGABRT, SIGFPE, SIGBUS, SIGILL};
    for (const int signal_number : signals) {
        ::sigaction(signal_number, &action, nullptr);
    }
}

}  // namespace

#endif
