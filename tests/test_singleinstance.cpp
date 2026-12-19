#include <doctest/doctest.h>
#include "test_env.h"
#include "test_env.h"

#include "os/DataDir.h"
#include "os/SingleInstance.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

namespace {

// Scoped environment override (set in the constructor, restored in the
// destructor), following the pattern in tests/test_datadir_permissions.cpp.
class EnvOverride {
public:
    EnvOverride(const std::string& name, const std::string& value) : name_(name) {
        const char* old = std::getenv(name.c_str());
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::SetEnv(name.c_str(), value.c_str());
    }
    ~EnvOverride() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

std::string ReadFile(const std::string& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

TEST_CASE("single-instance lock is tri-state and per-user (P1-10, audit M9)") {
    const std::filesystem::path base = std::filesystem::temp_directory_path() /
                                       ("lwf-singleinst-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base / "ok", ec);
    std::filesystem::create_directories(base / "held", ec);
    std::filesystem::create_directories(base / "link", ec);
    std::filesystem::create_directories(base / "stale", ec);

    const std::string name = "lwf-test-daemon";

    SUBCASE("fresh lock path acquires ok, is 0600, carries the pid, re-acquires") {
        const std::string lock_path = (base / "ok" / (name + ".lock")).string();
        {
            SingleInstance a(name, (base / "ok").string());
            CHECK(a.Result() == SingleInstanceResult::Ok);
            CHECK(a.IsFirstInstance());
        }
        REQUIRE(std::filesystem::exists(lock_path));
        struct stat st {};
        REQUIRE(::stat(lock_path.c_str(), &st) == 0);
        // P1-9 follow-up: explicit 0600 so a permissive caller umask (or a
        // lock file pre-created looser) cannot expose the pid file.
        CHECK((st.st_mode & 0777) == 0600);
        CHECK(ReadFile(lock_path) == std::to_string(::getpid()) + "\n");
        {
            // The flock died with the fd above; the stale file alone must
            // not block a new instance.
            SingleInstance b(name, (base / "ok").string());
            CHECK(b.Result() == SingleInstanceResult::Ok);
        }
    }

    SUBCASE("a pre-held lock reports conflict, not error") {
        const std::string lock_path = (base / "held" / (name + ".lock")).string();
        const int fd = ::open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        REQUIRE(fd >= 0);
        REQUIRE(::flock(fd, LOCK_EX | LOCK_NB) == 0);
        {
            SingleInstance c(name, (base / "held").string());
            CHECK(c.Result() == SingleInstanceResult::Conflict);
            CHECK_FALSE(c.IsFirstInstance());
        }
        ::close(fd);
    }

    SUBCASE("a symlink at the lock path is an error, not a conflict") {
        const std::string target = (base / "link" / "real.lock").string();
        const std::string lock_path = (base / "link" / (name + ".lock")).string();
        REQUIRE(::symlink(target.c_str(), lock_path.c_str()) == 0);
        SingleInstance d(name, (base / "link").string());
        CHECK(d.Result() == SingleInstanceResult::Error);
        CHECK_FALSE(d.IsFirstInstance());
    }

    SUBCASE("a stale longer pid is truncated away on re-acquire") {
        const std::string lock_path = (base / "stale" / (name + ".lock")).string();
        {
            std::ofstream stale(lock_path);
            stale << "999999999999\n";
        }
        {
            SingleInstance e(name, (base / "stale").string());
            CHECK(e.Result() == SingleInstanceResult::Ok);
        }
        CHECK(ReadFile(lock_path) == std::to_string(::getpid()) + "\n");
    }

    SUBCASE("the lock lands in XDG_RUNTIME_DIR or the data dir, never /tmp") {
        const std::string runtime = (base / "runtime").string();
        std::filesystem::create_directories(runtime, ec);
        {
            EnvOverride xdg("XDG_RUNTIME_DIR", runtime);
            SingleInstance f(name + "-rt");
            CHECK(f.Result() == SingleInstanceResult::Ok);
            CHECK(std::filesystem::exists(runtime + "/" + name + "-rt.lock"));
        }
        {
            // Empty XDG_RUNTIME_DIR counts as unset; GetDataDir() honors
            // LWF_HOME, which must exist (the override is used verbatim).
            std::filesystem::create_directories(base / "home", ec);
            EnvOverride xdg("XDG_RUNTIME_DIR", "");
            EnvOverride home("LWF_HOME", (base / "home").string());
            SingleInstance g(name + "-home");
            CHECK(g.Result() == SingleInstanceResult::Ok);
            CHECK(std::filesystem::exists((base / "home" / (name + "-home.lock")).string()));
            CHECK_FALSE(std::filesystem::exists((std::filesystem::temp_directory_path() / (name + "-home.lock")).string()));
        }
    }

    std::filesystem::remove_all(base, ec);
}
