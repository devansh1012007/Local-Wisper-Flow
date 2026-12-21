#include "core/AtomicFile.h"
#include "test_env.h"

#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

std::string TempDir(const char* name) {
    // W09-3: pid-scoped so a concurrent lwf_tests run cannot remove_all
    // this process's fixture dir mid-case.
    const std::string dir =
        (std::filesystem::temp_directory_path() /
         (std::string("lwf_test_atomic_") + lwf_test::PidToken() + "_" + name))
            .string();
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::trunc);
    file << content;
}

std::string ReadFile(const std::string& path) {
    std::ifstream file(path);
    std::ostringstream stream;
    stream << file.rdbuf();
    return stream.str();
}

// R02-4: tmp files are unique per write ("<name>.tmp.<pid>.<counter>"), so
// "no tmp left behind" means no file with that prefix remains.
bool AnyTmpLeftovers(const std::string& dir, const std::string& file_name) {
    std::error_code ec;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(dir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind(file_name + ".tmp", 0) == 0) {
            return true;
        }
    }
    return false;
}

}

TEST_CASE("WriteAtomic writes the full content and leaves no tmp behind") {
    const std::string dir = TempDir("roundtrip");
    const std::string path = (std::filesystem::path(dir) / "notes.txt").string();

    CHECK(lwf::WriteAtomic(path, "hello\nworld\n"));
    CHECK(ReadFile(path) == "hello\nworld\n");
    CHECK_FALSE(AnyTmpLeftovers(dir, "notes.txt"));
}

TEST_CASE("WriteAtomic overwrites existing content") {
    const std::string dir = TempDir("overwrite");
    const std::string path = (std::filesystem::path(dir) / "data.json").string();

    WriteFile(path, "old value");
    CHECK(lwf::WriteAtomic(path, "new value"));
    CHECK(ReadFile(path) == "new value");

    CHECK(lwf::WriteAtomic(path, ""));
    CHECK(ReadFile(path).empty());
}

TEST_CASE("WriteAtomic ignores a stale tmp left by an interrupted write") {
    const std::string dir = TempDir("stale");
    const std::string path = (std::filesystem::path(dir) / "config.json").string();

    WriteFile(path, "committed");
    WriteFile(path + ".tmp.123.4", "partial garbage from a crash");

    CHECK(lwf::WriteAtomic(path, "next committed"));
    CHECK(ReadFile(path) == "next committed");
    // R02-4: every write uses its own unique tmp, so the interrupted
    // write's tmp is never consumed or renamed into place.
    CHECK(ReadFile(path + ".tmp.123.4") == "partial garbage from a crash");
}

TEST_CASE("WriteAtomic fails when the target path is a directory and cleans its tmp") {
    const std::string dir = TempDir("isdir");
    const std::string path = (std::filesystem::path(dir) / "config.json").string();
    std::filesystem::create_directories(path);

    CHECK_FALSE(lwf::WriteAtomic(path, "content"));
    CHECK(std::filesystem::is_directory(path));
    CHECK_FALSE(AnyTmpLeftovers(dir, "config.json"));
}

TEST_CASE("WriteAtomic preserves binary content with NUL bytes") {
    const std::string dir = TempDir("binary");
    const std::string path = (std::filesystem::path(dir) / "blob.bin").string();
    const std::string content("a\0b\0c", 5);

    CHECK(lwf::WriteAtomic(path, content));
    CHECK(ReadFile(path) == content);
    CHECK_FALSE(AnyTmpLeftovers(dir, "blob.bin"));
}

TEST_CASE("WriteAtomic into a missing directory fails and creates nothing") {
    const std::string dir = TempDir("nodir");
    const std::string path = (std::filesystem::path(dir) / "absent" / "file.txt").string();

    CHECK_FALSE(lwf::WriteAtomic(path, "content"));
    CHECK_FALSE(std::filesystem::exists(path));
    CHECK(std::filesystem::is_empty(dir));
}

TEST_CASE("UniqueTmpPath is unique per call and tagged onto the target") {
    const std::string first = lwf::UniqueTmpPath("/x/config.json");
    const std::string second = lwf::UniqueTmpPath("/x/config.json");
    CHECK(first != second);
    CHECK(first.rfind("/x/config.json.tmp.", 0) == 0);
}

TEST_CASE("SyncFileToDisk syncs an existing file and reports a missing one") {
    const std::string dir = TempDir("sync");
    const std::string path = (std::filesystem::path(dir) / "sync.txt").string();
    WriteFile(path, "data");

    CHECK(lwf::SyncFileToDisk(path));
    CHECK_FALSE(lwf::SyncFileToDisk((std::filesystem::path(dir) / "missing.txt").string()));
    CHECK(lwf::SyncParentDirectory(path));
}
