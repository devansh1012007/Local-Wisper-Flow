#include "doctest/doctest.h"

#include "cli/CliAlias.h"
#include "os/LinuxHotkeyEvdev.h"
#include "os/LinuxCleanupPrompts.h"
#include "os/LinuxSecrets.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        path = std::filesystem::temp_directory_path() /
               ("lwf_secrets_alias_test_" + std::to_string(::getpid()) + "_" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

}  // namespace

TEST_CASE("LinuxSecrets saves, reads, masks, clears with 0600 permissions") {
    TempDir tmp;
    const std::string secrets_path = lwf::secrets::SecretsPath(tmp.path.string());

    CHECK(lwf::secrets::MaskSecret("") == "(not set)");
    CHECK(lwf::secrets::MaskSecret("abc") == "set (****)");
    CHECK(lwf::secrets::MaskSecret("sk-live-12345678") == "set (****5678)");

    REQUIRE(lwf::secrets::SaveSecret("GNANI_API_KEY", "gnani-secret-9999", secrets_path));
    CHECK(lwf::secrets::ReadStoredSecret("GNANI_API_KEY", secrets_path) == "gnani-secret-9999");

    struct stat st{};
    REQUIRE(::stat(secrets_path.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    REQUIRE(lwf::secrets::SaveSecret("ELEVENLABS_API_KEY", "el-key-4242", secrets_path));
    CHECK(lwf::secrets::ReadStoredSecret("GNANI_API_KEY", secrets_path) == "gnani-secret-9999");
    CHECK(lwf::secrets::ReadStoredSecret("ELEVENLABS_API_KEY", secrets_path) == "el-key-4242");

    REQUIRE(lwf::secrets::SaveSecret("GNANI_API_KEY", "", secrets_path));
    CHECK(lwf::secrets::ReadStoredSecret("GNANI_API_KEY", secrets_path).empty());
    CHECK(lwf::secrets::ReadStoredSecret("ELEVENLABS_API_KEY", secrets_path) == "el-key-4242");
}

TEST_CASE("CliAlias installs and updates lwf symlink and preserves non-symlink files") {
    TempDir tmp;
    const std::string bin_dir = (tmp.path / "bin").string();
    const std::string target1 = (tmp.path / "local-wisper-flow-v1").string();
    const std::string target2 = (tmp.path / "local-wisper-flow-v2").string();

    CHECK(lwf::cli::alias::PathContainsDir("/usr/bin:" + bin_dir + ":/bin", bin_dir));
    CHECK_FALSE(lwf::cli::alias::PathContainsDir("/usr/bin:/bin", bin_dir));

    const auto r1 = lwf::cli::alias::InstallLwfAlias(target1, bin_dir, bin_dir + ":/usr/bin");
    CHECK(r1.ok);
    CHECK(r1.in_path);
    CHECK(std::filesystem::is_symlink(r1.alias_path));
    CHECK(std::filesystem::read_symlink(r1.alias_path) == std::filesystem::path(target1));

    const auto r1_again = lwf::cli::alias::InstallLwfAlias(target1, bin_dir, "/usr/bin");
    CHECK(r1_again.ok);
    CHECK_FALSE(r1_again.in_path);

    const auto r2 = lwf::cli::alias::InstallLwfAlias(target2, bin_dir, bin_dir);
    CHECK(r2.ok);
    CHECK(std::filesystem::read_symlink(r2.alias_path) == std::filesystem::path(target2));

    std::filesystem::remove(r2.alias_path);
    {
        std::ofstream regular(r2.alias_path);
        regular << "custom script\n";
    }
    const auto r3 = lwf::cli::alias::InstallLwfAlias(target2, bin_dir, bin_dir);
    CHECK_FALSE(r3.ok);
    CHECK_FALSE(std::filesystem::is_symlink(r2.alias_path));
}

TEST_CASE("EvdevLearnTracker captures modifier-only holds, combos, Escape cancel, and timeout") {
    EvdevLearnTracker tracker;
    const std::int64_t deadline = 10000;

    CHECK(tracker.OnEvent(true, 0xA5, 100, deadline) == EvdevLearnExit::Ignore);
    CHECK(tracker.OnTick(500, deadline) == EvdevLearnExit::Ignore);
    CHECK(tracker.OnTick(700, deadline) == EvdevLearnExit::Capture);
    CHECK(tracker.CapturedLabel() == "Rightalt");

    tracker.Reset();
    CHECK(tracker.OnEvent(true, 0x5B, 1000, deadline) == EvdevLearnExit::Ignore);
    CHECK(tracker.OnTick(1600, deadline) == EvdevLearnExit::Capture);
    CHECK(tracker.CapturedLabel() == "Win");

    tracker.Reset();
    CHECK(tracker.OnEvent(true, 0x11, 2000, deadline) == EvdevLearnExit::Ignore);
    CHECK(tracker.OnEvent(true, 0x20, 2100, deadline) == EvdevLearnExit::Capture);
    CHECK(tracker.CapturedLabel() == "Ctrl+Space");

    tracker.Reset();
    CHECK(tracker.OnEvent(true, 0xA5, 3000, deadline) == EvdevLearnExit::Ignore);
    CHECK(tracker.OnEvent(true, 0x1B, 3050, deadline) == EvdevLearnExit::Cancel);

    tracker.Reset();
    CHECK(tracker.OnTick(10000, deadline) == EvdevLearnExit::Cancel);
}

TEST_CASE("EvdevLearnPhase guarantees no idle gap between Request and End") {
    EvdevLearnPhase phase;
    CHECK_FALSE(phase.Busy());
    phase.Request();
    CHECK(phase.Busy());
    CHECK(phase.Begin());
    CHECK(phase.Busy());
    phase.Request();
    CHECK_FALSE(phase.End());
    CHECK(phase.Busy());
    CHECK(phase.Begin());
    CHECK(phase.End());
    CHECK_FALSE(phase.Busy());
}

TEST_CASE("LinuxCleanupPrompts supports built-ins, custom CRUD, and atomic 0600 persistence") {
    const std::string dir = "/tmp/lwf_test_prompts_" + std::to_string(::getpid());
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    auto store = lwf::prompts::LoadPrompts(dir);
    CHECK(store.active_id == "default");
    CHECK(lwf::prompts::ActivePromptText(store).empty());
    CHECK(lwf::prompts::BuiltInPrompts().size() >= 5);

    std::string err;
    CHECK(lwf::prompts::SetActivePrompt(store, "concise", err));
    CHECK(lwf::prompts::ActivePromptText(store).find("concise") != std::string::npos);

    const std::string cid = lwf::prompts::AddCustomPrompt(
        store, "Slack Casual", "Rewrite as a brief, friendly Slack message.", err);
    REQUIRE_FALSE(cid.empty());
    CHECK(store.active_id == cid);
    CHECK(lwf::prompts::ActivePromptName(store) == "Slack Casual");
    CHECK(lwf::prompts::ActivePromptText(store) == "Rewrite as a brief, friendly Slack message.");

    REQUIRE(lwf::prompts::SavePrompts(dir, store, err));
    struct stat st{};
    REQUIRE(::stat(lwf::prompts::PromptsPath(dir).c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    auto reloaded = lwf::prompts::LoadPrompts(dir);
    CHECK(reloaded.active_id == cid);
    CHECK(lwf::prompts::ActivePromptText(reloaded) == "Rewrite as a brief, friendly Slack message.");

    CHECK(lwf::prompts::UpdateCustomPrompt(reloaded, cid, "Keep it ultra brief.", err));
    CHECK(lwf::prompts::ActivePromptText(reloaded) == "Keep it ultra brief.");

    CHECK_FALSE(lwf::prompts::DeleteCustomPrompt(reloaded, "concise", err));
    CHECK(lwf::prompts::DeleteCustomPrompt(reloaded, cid, err));
    CHECK(reloaded.active_id == "default");
    CHECK(lwf::prompts::ActivePromptText(reloaded).empty());

    std::filesystem::remove_all(dir, ec);
}
