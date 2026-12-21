#include "Fakes.h"

#include "core/TransformManager.h"

#include <doctest/doctest.h>

// R23-4: the case below counts live threads via /proc/self/status, which
// only exists on Linux. Instead of registering a never-failing `CHECK(true)`
// placeholder on other platforms (coverage theater), the whole case is only
// compiled and registered on Linux.
#ifdef __linux__

#include <atomic>
#include <chrono>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace lwf_test;

void WriteTransformFile(const char* path) {
    std::ofstream file(path);
    file << R"([
        {"name": "Fix Grammar", "prompt": "Fix: {text}"}
    ])";
}

int CountThreads() {
    std::ifstream file("/proc/self/status");
    std::string line;
    while (std::getline(file, line)) {
        if (line.rfind("Threads:", 0) == 0) {
            std::istringstream stream(line.substr(8));
            int count = 0;
            stream >> count;
            return count;
        }
    }
    return -1;
}

}  // namespace

TEST_CASE("one thousand transform calls run on a single worker") {
    WriteTransformFile("transforms_test_tmp.json");
    PassthroughLlm llm;
    const int threads_before = CountThreads();
    REQUIRE(threads_before > 0);

    std::atomic<int> completed{0};
    {
        TransformManager manager(llm, "transforms_test_tmp.json");
        for (int i = 0; i < 1000; ++i) {
            manager.ExecuteTransform("Fix Grammar", "  word   " + std::to_string(i) + "  ",
                                     [&](std::string) { completed.fetch_add(1); });
        }
        for (int i = 0; i < 2000 && completed.load() < 1000; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(completed.load() == 1000);
        // One worker at a time: exactly one thread on top of the baseline
        // serves all thousand calls.
        CHECK(CountThreads() == threads_before + 1);
    }
    // The manager (and with it its worker thread) is destroyed by now, but
    // the /proc/self/status census can lag the join on a loaded CI box or
    // under TSan. Poll briefly instead of asserting on one immediate
    // sample (R23-3).
    bool threads_back_to_baseline = false;
    for (int i = 0; i < 400 && !threads_back_to_baseline; ++i) {
        threads_back_to_baseline = CountThreads() <= threads_before;
        if (!threads_back_to_baseline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    CHECK(threads_back_to_baseline);
}

#endif  // __linux__
