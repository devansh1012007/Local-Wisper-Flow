#include "core/ConfigManager.h"
#include "test_env.h"
#include "core/PathResolver.h"
#include "os/DataDir.h"
#include "V0ConfigFixture.h"

#include <doctest/doctest.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string TempDir(const char* name) {
    // W09-3: pid-scoped so a concurrent lwf_tests run cannot remove_all
    // this process's config fixture dir mid-case.
    const std::string dir =
        (std::filesystem::temp_directory_path() /
         (std::string("lwf_test_") + lwf_test::PidToken() + "_" + name))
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

}

TEST_CASE("settings round trip preserves known and unknown keys") {
    const std::string dir = TempDir("roundtrip");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    WriteFile(cfg, R"({"hotkey_code": 33, "vendor_future_key": {"nested": [1,2]}})");

    {
        SettingsStore store(cfg);
        CHECK(store.GetInt("hotkey_code") == 33);
        store.SetInt("min_hold_ms", 400);
        store.SetString("whisper_model_path", "ggml-tiny.bin");
        store.Save();
    }
    {
        SettingsStore store(cfg);
        CHECK(store.GetInt("min_hold_ms") == 400);
        CHECK(store.GetString("whisper_model_path") == "ggml-tiny.bin");
        CHECK(store.GetInt("hotkey_code") == 33);
    }
    const std::string saved = ReadFile(cfg);
    CHECK(saved.find("vendor_future_key") != std::string::npos);
    CHECK(saved.find("hotkey_code") != std::string::npos);
}

TEST_CASE("mini badge position persists and defaults to auto placement") {
    const std::string dir = TempDir("minipos");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();

    // No stored position: the sentinel default means "use the default anchor".
    {
        SettingsStore store(cfg);
        CHECK(store.GetInt("mini_x") == -1);
        CHECK(store.GetInt("mini_y") == -1);
        store.SetInt("mini_x", 1712);
        store.SetInt("mini_y", 880);
        store.Save();
    }
    {
        SettingsStore store(cfg);
        CHECK(store.GetInt("mini_x") == 1712);
        CHECK(store.GetInt("mini_y") == 880);
    }
}

TEST_CASE("v0 config loads with defaults for new keys") {
    SeedV0Config();
    SettingsStore store("tests/data/config_v0.json");
    CHECK(store.GetInt("hotkey_code") == 165);
    CHECK(store.GetString("whisper_model_path") == "ggml-base.en.bin");
    CHECK(store.GetDouble("vad_threshold") == doctest::Approx(0.6));
    CHECK(store.GetBool("use_remote") == false);
    CHECK(store.GetInt("min_hold_ms") == 250);
    CHECK(store.GetString("hotkey_cancel") == "Escape");
    CHECK_FALSE(store.CorruptOnLastLoad());
}

TEST_CASE("out of range values are clamped and reported") {
    const std::string dir = TempDir("clamp");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    WriteFile(cfg, R"({"vad_threshold": 7.5, "min_hold_ms": -100})");

    SettingsStore store(cfg);
    CHECK(store.GetDouble("vad_threshold") == doctest::Approx(1.0));
    CHECK(store.GetInt("min_hold_ms") == 50);
    // R21-7: assert WHICH keys were clamped, not just how many.
    const std::vector<std::string> clamped = store.ClampedOnLastLoad();
    REQUIRE(clamped.size() == 2);
    CHECK(std::find(clamped.begin(), clamped.end(), "vad_threshold") != clamped.end());
    CHECK(std::find(clamped.begin(), clamped.end(), "min_hold_ms") != clamped.end());
}

TEST_CASE("clipboard restore delay has a safe default and clamps its range") {
    const std::string dir = TempDir("clipboard-restore-delay");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    {
        SettingsStore store(cfg);
        CHECK(store.GetInt("clipboard_restore_delay_ms") == 1500);
        store.SetInt("clipboard_restore_delay_ms", 20000);
        store.Save();
    }
    {
        SettingsStore store(cfg);
        CHECK(store.GetInt("clipboard_restore_delay_ms") == 10000);
        CHECK(store.ClampedOnLastLoad().empty());
    }
    std::filesystem::remove_all(dir);
}

TEST_CASE("history and pre-roll privacy switches are live settings") {
    const std::string dir = TempDir("liveprivacy");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    SettingsStore store(cfg);

    CHECK(store.IsHotApply("history_enabled"));
    CHECK(store.IsHotApply("preroll_enabled"));
    CHECK(store.IsHotApply("preroll_ms"));
    CHECK_FALSE(store.IsHotApply("history_max_entries"));
}

TEST_CASE("corrupt config is renamed to .bad and defaults load") {
    const std::string dir = TempDir("corrupt");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    WriteFile(cfg, "{ this is not json !!!");

    SettingsStore store(cfg);
    CHECK(store.CorruptOnLastLoad());
    CHECK(std::filesystem::exists(cfg + ".bad"));
    CHECK(store.GetInt("min_hold_ms") == 250);
}

TEST_CASE("corrupt config with a corrupt .bak still loads defaults") {
    const std::string dir = TempDir("bakcorrupt");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    WriteFile(cfg, "{ this is not json !!!");
    WriteFile(cfg + ".bak", "also not json");

    SettingsStore store(cfg);
    CHECK(store.CorruptOnLastLoad());
    CHECK(std::filesystem::exists(cfg + ".bad"));
    CHECK(store.GetInt("min_hold_ms") == 250);
}

TEST_CASE("corrupt config is restored from its .bak when one parses") {
    const std::string dir = TempDir("bakrestore");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    {
        SettingsStore store(cfg);
        store.SetInt("min_hold_ms", 333);
        store.Save();  // first save: no prior file, so no .bak yet
        store.SetInt("min_hold_ms", 444);
        store.Save();  // .bak now holds the previous (333) save
    }
    WriteFile(cfg, "{ this is not json !!!");

    // R02-6: the corrupt primary is moved aside and the last good .bak is
    // restored instead of factory defaults.
    SettingsStore restored(cfg);
    CHECK(restored.CorruptOnLastLoad());
    CHECK(std::filesystem::exists(cfg + ".bad"));
    CHECK(restored.GetInt("min_hold_ms") == 333);

    // Recovery is written back, not merely kept in memory: a fresh process
    // must load the same settings without needing the .bak again.
    CHECK(std::filesystem::is_regular_file(cfg));
    SettingsStore recovered_again(cfg);
    CHECK_FALSE(recovered_again.CorruptOnLastLoad());
    CHECK(recovered_again.GetInt("min_hold_ms") == 333);
}

TEST_CASE("corrupt config that cannot be renamed aside still loads defaults") {
    const std::string dir = TempDir("badrename");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    WriteFile(cfg, "{ this is not json !!!");
    // A directory where .bad would go makes the rename fail persistently;
    // the old code recursed forever in that case (R02-3).
    std::filesystem::create_directories(cfg + ".bad/occupied");

    SettingsStore store(cfg);
    CHECK(store.CorruptOnLastLoad());
    CHECK(store.GetInt("min_hold_ms") == 250);
    CHECK(std::filesystem::is_regular_file(cfg));  // corrupt file untouched
}

TEST_CASE("stale tmp file does not break loading and save keeps a backup") {
    const std::string dir = TempDir("powerloss");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    WriteFile(cfg, R"({"hotkey_code": 10})");

    SettingsStore store(cfg);
    CHECK(store.GetInt("hotkey_code") == 10);
    store.SetInt("hotkey_code", 11);
    store.Save();
    WriteFile(cfg + ".tmp.999.1", "garbage from a crash");
    store.SetInt("hotkey_code", 12);
    store.Save();

    SettingsStore reloaded(cfg);
    CHECK(reloaded.GetInt("hotkey_code") == 12);
    CHECK(std::filesystem::exists(cfg + ".bak"));
}

TEST_CASE("concurrent get and set from eight threads is safe") {
    const std::string dir = TempDir("threads");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    WriteFile(cfg, "{}");

    SettingsStore store(cfg);
    std::vector<std::thread> threads;
    std::atomic<bool> mismatch{false};
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&store, t, &mismatch] {
            for (int i = 0; i < 200; ++i) {
                store.SetInt("min_hold_ms", 100 + ((t + i) % 400));
                const int value = store.GetInt("min_hold_ms");
                if (value < 50 || value > 5000) {
                    mismatch.store(true);
                }
                (void)store.GetBool("sound_enabled");
                (void)store.GetString("remote_endpoint");
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK_FALSE(mismatch.load());
}

TEST_CASE("config manager delegates and exposes setters") {
    const std::string dir = TempDir("cm");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    WriteFile(cfg, R"({"hotkey_code": 165, "whisper_model_path": "ggml-base.en.bin", "vad_threshold": 0.6})");

    ConfigManager config(cfg);
    CHECK(config.HotkeyCode() == 165);
    config.SetVadThreshold(0.9f);
    config.SetUseRemote(true);
    config.SetRemoteEndpoint("127.0.0.1:1234");
    config.Save();
    config.Reload();

    CHECK(config.VadThreshold() == doctest::Approx(0.9f));
    CHECK(config.UseRemote());
    CHECK(config.RemoteEndpoint() == "127.0.0.1:1234");
    CHECK(config.WhisperModelPath() == "ggml-base.en.bin");
}

TEST_CASE("path resolver prefers data dir then exe dir then as-is") {
    const std::string dir = TempDir("resolver");
    std::filesystem::create_directories((std::filesystem::path(dir) / "data" / "models").string());
    std::filesystem::create_directories((std::filesystem::path(dir) / "exe" / "models").string());
    const std::string in_data = (std::filesystem::path(dir) / "data" / "models" / "m.bin").string();
    const std::string in_exe = (std::filesystem::path(dir) / "exe" / "models" / "m.bin").string();
    WriteFile(in_data, "d");
    WriteFile(in_exe, "e");

    // kink 9: pass the base dirs natively joined - on MSVC the resolver's
    // fs::path join produces backslash separators, so a "dir + \"/data\""
    // prefix would never equal the natively-built expectations.
    const std::string data_dir = (std::filesystem::path(dir) / "data").string();
    const std::string exe_dir = (std::filesystem::path(dir) / "exe").string();
    CHECK(ResolveDataPath("/abs/model.bin", data_dir, exe_dir) == "/abs/model.bin");
    CHECK(ResolveDataPath("models/m.bin", data_dir, exe_dir) == in_data);
    std::filesystem::remove(in_data);
    CHECK(ResolveDataPath("models/m.bin", data_dir, exe_dir) == in_exe);
    std::filesystem::remove(in_exe);
    CHECK(ResolveDataPath("models/m.bin", data_dir, exe_dir) == "models/m.bin");
    CHECK(ResolveDataPath("", dir, dir).empty());
}

TEST_CASE("data dir honors LWF_HOME override") {
    const std::string dir = TempDir("lwfhomedir");
    lwf_test::SetEnv("LWF_HOME", dir.c_str());
    CHECK(GetDataDir() == dir);
    lwf_test::UnsetEnv("LWF_HOME");
}

TEST_CASE("preroll_enabled and preroll_ms are persisted schema rows with clamps") {
    // Issue #47: shape first - an opt-in Bool row (default false: the mic
    // stays closed between dictations until the user asks for the pre-roll)
    // and an Int row defaulting to 350 with the 0..1000 clamp range that
    // EngineSettings.preroll_ms / ClampPrerollMs mirror. Live on Linux
    // since the #141 privacy wave (hot_apply true: the SIGHUP reload calls
    // engine.SetSettings with the fresh snapshot, which rebuilds the
    // pre-roll ring and closes rolling capture when disabled).
    bool found_enabled = false;
    bool found_ms = false;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == "preroll_enabled") {
            found_enabled = true;
            CHECK(entry.type == SettingsStore::Type::Bool);
            CHECK(entry.default_value == 0.0);
            CHECK(entry.hot_apply == true);
        }
        if (std::string(entry.key) == "preroll_ms") {
            found_ms = true;
            CHECK(entry.type == SettingsStore::Type::Int);
            CHECK(entry.default_value == 350.0);
            CHECK(entry.min_value == 0.0);
            CHECK(entry.max_value == 1000.0);
            CHECK(entry.hot_apply == true);
        }
    }
    REQUIRE(found_enabled);
    REQUIRE(found_ms);

    // Behavior: defaults load on a fresh store, values persist through a
    // save/load round trip, and out-of-range windows clamp to the schema
    // bounds with the key reported by ClampedOnLastLoad.
    const std::string dir = TempDir("preroll");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    {
        SettingsStore store(cfg);
        CHECK(store.HasKey("preroll_enabled"));
        CHECK(store.GetBool("preroll_enabled") == false);
        CHECK(store.HasKey("preroll_ms"));
        CHECK(store.GetInt("preroll_ms") == 350);
        store.SetBool("preroll_enabled", true);
        store.SetInt("preroll_ms", 500);
        store.Save();
    }
    {
        SettingsStore store(cfg);
        CHECK(store.GetBool("preroll_enabled") == true);
        CHECK(store.GetInt("preroll_ms") == 500);
    }
    {
        WriteFile(cfg, R"({"preroll_enabled": true, "preroll_ms": 5000})");
        SettingsStore store(cfg);
        CHECK(store.GetBool("preroll_enabled") == true);
        CHECK(store.GetInt("preroll_ms") == 1000);
        const std::vector<std::string> clamped = store.ClampedOnLastLoad();
        REQUIRE(clamped.size() == 1);
        CHECK(clamped[0] == "preroll_ms");
    }
    {
        WriteFile(cfg, R"({"preroll_ms": -25})");
        SettingsStore store(cfg);
        CHECK(store.GetInt("preroll_ms") == 0);
    }
}

TEST_CASE("release_hangover_ms is a persisted schema row with default and clamps") {
    // Issue #25: shape first - an Int row defaulting to 200 with the clamp
    // range 0..500 (the EngineSettings default the engine consumes must
    // match it), restart-only on Linux (hot_apply false: the daemon builds
    // EngineSettings at startup; the SIGHUP reload does not push engine
    // settings into the running engine).
    bool found = false;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == "release_hangover_ms") {
            found = true;
            CHECK(entry.type == SettingsStore::Type::Int);
            CHECK(entry.default_value == 200.0);
            CHECK(entry.min_value == 0.0);
            CHECK(entry.max_value == 500.0);
            CHECK(entry.hot_apply == false);
        }
    }
    REQUIRE(found);

    // Behavior: the default loads on a fresh store, SetInt persists through
    // a save/load round trip, and out-of-range values clamp to the schema
    // bounds with the key reported by ClampedOnLastLoad.
    const std::string dir = TempDir("hangover");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    {
        SettingsStore store(cfg);
        CHECK(store.HasKey("release_hangover_ms"));
        CHECK(store.GetInt("release_hangover_ms") == 200);
        store.SetInt("release_hangover_ms", 350);
        store.Save();
    }
    {
        SettingsStore store(cfg);
        CHECK(store.GetInt("release_hangover_ms") == 350);
    }
    {
        WriteFile(cfg, R"({"release_hangover_ms": 5000})");
        SettingsStore store(cfg);
        CHECK(store.GetInt("release_hangover_ms") == 500);
        const std::vector<std::string> clamped = store.ClampedOnLastLoad();
        REQUIRE(clamped.size() == 1);
        CHECK(clamped[0] == "release_hangover_ms");
    }
    {
        WriteFile(cfg, R"({"release_hangover_ms": -25})");
        SettingsStore store(cfg);
        CHECK(store.GetInt("release_hangover_ms") == 0);
    }
}

TEST_CASE("silence trim rows are persisted schema rows with defaults and clamps") {
    // Issue #51: shape first - an opt-in Bool (silence_trim_enabled, default
    // false, mirroring the EngineSettings default) and an Int pad
    // (silence_trim_pad_ms, default 150, clamp 0..500). Both restart-only on
    // Linux (hot_apply false: the daemon builds EngineSettings at startup;
    // the SIGHUP reload does not push engine settings into the running
    // engine) - the same class as release_hangover_ms.
    bool found_enabled = false;
    bool found_pad = false;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == "silence_trim_enabled") {
            found_enabled = true;
            CHECK(entry.type == SettingsStore::Type::Bool);
            CHECK(entry.default_value == 0.0);
            CHECK(entry.hot_apply == false);
        }
        if (std::string(entry.key) == "silence_trim_pad_ms") {
            found_pad = true;
            CHECK(entry.type == SettingsStore::Type::Int);
            CHECK(entry.default_value == 150.0);
            CHECK(entry.min_value == 0.0);
            CHECK(entry.max_value == 500.0);
            CHECK(entry.hot_apply == false);
        }
    }
    REQUIRE(found_enabled);
    REQUIRE(found_pad);

    // Behavior: the defaults load on a fresh store, edits persist through a
    // save/load round trip, and out-of-range pad values clamp to the schema
    // bounds with the key reported by ClampedOnLastLoad.
    const std::string dir = TempDir("silencetrim");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    {
        SettingsStore store(cfg);
        CHECK(store.HasKey("silence_trim_enabled"));
        CHECK(store.GetBool("silence_trim_enabled") == false);
        CHECK(store.HasKey("silence_trim_pad_ms"));
        CHECK(store.GetInt("silence_trim_pad_ms") == 150);
        store.SetBool("silence_trim_enabled", true);
        store.SetInt("silence_trim_pad_ms", 300);
        store.Save();
    }
    {
        SettingsStore store(cfg);
        CHECK(store.GetBool("silence_trim_enabled") == true);
        CHECK(store.GetInt("silence_trim_pad_ms") == 300);
    }
    {
        WriteFile(cfg, R"({"silence_trim_pad_ms": 9000})");
        SettingsStore store(cfg);
        CHECK(store.GetInt("silence_trim_pad_ms") == 500);
        const std::vector<std::string> clamped = store.ClampedOnLastLoad();
        REQUIRE(clamped.size() == 1);
        CHECK(clamped[0] == "silence_trim_pad_ms");
    }
    {
        WriteFile(cfg, R"({"silence_trim_pad_ms": -40})");
        SettingsStore store(cfg);
        CHECK(store.GetInt("silence_trim_pad_ms") == 0);
    }
}

TEST_CASE("GUI-14: theme schema row defaults to dark and hot-applies") {
    bool found = false;
    for (const auto& entry : SettingsStore::Schema()) {
        if (std::string(entry.key) == "theme") {
            found = true;
            CHECK(entry.type == SettingsStore::Type::String);
            CHECK(std::string(entry.default_string) == "dark");
            CHECK(entry.hot_apply);
        }
    }
    CHECK(found);
}
