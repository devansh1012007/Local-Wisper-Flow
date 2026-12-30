// Workstream A unit tests for `local-wisper-flow stt list | set` pure helpers
// (src/cli/SttCommand.cpp). Hermetic: uses temp SettingsStore configs and fake
// env/confirm callbacks; never prints API key values or touches the network.

#include "cli/SttCommand.h"
#include "core/SettingsStore.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <string>
#include <vector>

namespace {

std::string TempConfigPath(const char* name) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / (std::string("lwf-stt-cmd-") + name);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return (dir / "config.json").string();
}

}  // namespace

TEST_CASE("stt list shows local and all known cloud providers with active marker") {
    const auto env = [](const std::string& name) { return name == "ELEVENLABS_API_KEY"; };
    const auto rows = lwf::cli::stt::BuildProviderRows("elevenlabs", false, env);
    REQUIRE(rows.size() == 4);

    CHECK(rows[0].name == "local");
    CHECK_FALSE(rows[0].is_cloud);
    CHECK_FALSE(rows[0].active);

    CHECK(rows[1].name == "gnani");
    CHECK(rows[1].is_cloud);
    CHECK_FALSE(rows[1].active);
    CHECK(rows[1].env_var == "GNANI_API_KEY");
    CHECK_FALSE(rows[1].env_var_set);
    CHECK_FALSE(rows[1].host.empty());

    CHECK(rows[2].name == "elevenlabs");
    CHECK(rows[2].active);
    CHECK(rows[2].env_var == "ELEVENLABS_API_KEY");
    CHECK(rows[2].env_var_set);
    CHECK_FALSE(rows[2].consent_accepted);

    CHECK(rows[3].name == "muse");
    CHECK(rows[3].env_var == "META_MODEL_API_KEY");
    CHECK_FALSE(rows[3].env_var_set);

    const auto listed = lwf::cli::stt::ListProviders("elevenlabs", false, env);
    CHECK(listed.exit_code == 0);
    REQUIRE(listed.lines.size() == 4);
    CHECK(listed.lines[2].rfind("* elevenlabs", 0) == 0);
    CHECK(listed.lines[2].find("(set)") != std::string::npos);
    CHECK(listed.lines[2].find("not accepted") != std::string::npos);
    CHECK(listed.lines[1].find("(unset)") != std::string::npos);
}

TEST_CASE("parse stt set args accepts provider and --accept-consent in any order") {
    const auto a = lwf::cli::stt::ParseSttSetArgs({"elevenlabs", "--accept-consent"});
    CHECK(a.valid);
    CHECK(a.provider == "elevenlabs");
    CHECK(a.accept_consent);

    const auto b = lwf::cli::stt::ParseSttSetArgs({"--accept-consent", "gnani"});
    CHECK(b.valid);
    CHECK(b.provider == "gnani");
    CHECK(b.accept_consent);

    const auto c = lwf::cli::stt::ParseSttSetArgs({"local"});
    CHECK(c.valid);
    CHECK(c.provider == "local");
    CHECK_FALSE(c.accept_consent);

    CHECK_FALSE(lwf::cli::stt::ParseSttSetArgs({}).valid);
    CHECK_FALSE(lwf::cli::stt::ParseSttSetArgs({"--bogus", "gnani"}).valid);
    CHECK_FALSE(lwf::cli::stt::ParseSttSetArgs({"gnani", "extra"}).valid);
}

TEST_CASE("apply stt set enforces consent for cloud providers and persists valid choices") {
    const std::string cfg = TempConfigPath("consent");
    SettingsStore store(cfg);
    const auto no_env = [](const std::string&) { return false; };

    // Unknown provider fails without mutating store.
    const auto bad = lwf::cli::stt::ApplySttSet(store, "bogus", false, {}, no_env);
    CHECK(bad.exit_code == 1);
    CHECK(store.GetString("stt_provider") == "local");

    // Cloud provider without consent and without interactive confirmation is refused.
    const auto refused =
        lwf::cli::stt::ApplySttSet(store, "elevenlabs", false, {}, no_env);
    CHECK(refused.exit_code == 1);
    CHECK(store.GetString("stt_provider") == "local");
    CHECK_FALSE(store.GetBool("stt_consent_accepted"));
    REQUIRE(refused.lines.size() == 2);
    CHECK(refused.lines[1].find("--accept-consent") != std::string::npos);

    // Interactive decline also refuses.
    const auto declined = lwf::cli::stt::ApplySttSet(
        store, "gnani", false,
        [](const std::string&, const std::string&) { return false; }, no_env);
    CHECK(declined.exit_code == 1);
    CHECK(store.GetString("stt_provider") == "local");

    // Explicit --accept-consent persists provider and consent, warns about missing env var,
    // and reminds the user to restart the daemon.
    const auto accepted =
        lwf::cli::stt::ApplySttSet(store, "elevenlabs", true, {}, no_env);
    CHECK(accepted.exit_code == 0);
    CHECK(store.GetString("stt_provider") == "elevenlabs");
    CHECK(store.GetBool("stt_consent_accepted"));
    bool saw_env_warn = false;
    bool saw_restart = false;
    for (const std::string& line : accepted.lines) {
        if (line.find("ELEVENLABS_API_KEY") != std::string::npos) {
            saw_env_warn = true;
        }
        if (line.find("local-wisper-flow restart") != std::string::npos) {
            saw_restart = true;
        }
    }
    CHECK(saw_env_warn);
    CHECK(saw_restart);

    // Switching back to local succeeds and reminds to restart.
    const auto back_local =
        lwf::cli::stt::ApplySttSet(store, "local", false, {}, no_env);
    CHECK(back_local.exit_code == 0);
    CHECK(store.GetString("stt_provider") == "local");

    std::filesystem::remove_all(std::filesystem::path(cfg).parent_path());
}

TEST_CASE("ApplySttSet interactive accept, already-consented switch, and key-present silence") {
    const std::string path = TempConfigPath("stt_interactive_accept");
    SettingsStore store(path);

    std::string seen_provider;
    std::string seen_host;
    const auto accepted = lwf::cli::stt::ApplySttSet(
        store, "elevenlabs", /*accept_consent=*/false,
        [&](const std::string& p, const std::string& h) {
            seen_provider = p;
            seen_host = h;
            return true;
        },
        [](const std::string&) { return true; });
    CHECK(accepted.exit_code == 0);
    CHECK(seen_provider == "elevenlabs");
    CHECK(seen_host == "api.elevenlabs.io");
    CHECK(store.GetString("stt_provider") == "elevenlabs");
    CHECK(store.GetBool("stt_consent_accepted"));
    for (const std::string& line : accepted.lines) {
        CHECK(line.find("warning:") == std::string::npos);
    }

    const auto switched = lwf::cli::stt::ApplySttSet(
        store, "muse", /*accept_consent=*/false, nullptr,
        [](const std::string&) { return true; });
    CHECK(switched.exit_code == 0);
    CHECK(store.GetString("stt_provider") == "muse");

    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path).parent_path(), ec);
}
