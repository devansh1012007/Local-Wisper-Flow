#include <doctest/doctest.h>
#include "test_env.h"

#include "core/SettingsStore.h"
#include "ui/tui/SettingsMenuModel.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

std::string TempConfigPath(const char* tag) {
    return std::string(lwf_test::TempPath("lwf-test-tui-")) + tag + ".json";
}

// W06-2/W06-8: display width of a UTF-8 string - 1 column per
// non-continuation byte (the test data uses 1-column characters only).
std::size_t DisplayCols(const std::string& text) {
    std::size_t cols = 0;
    for (const char c : text) {
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) {
            ++cols;
        }
    }
    return cols;
}

}  // namespace

TEST_CASE("the model groups cover every schema key exactly once") {
    const std::string path = TempConfigPath("coverage");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    std::set<std::string> seen;
    for (const std::string& group : model.group_names()) {
        CHECK_FALSE(group.empty());
    }
    // Walk every group and collect its rows.
    std::set<std::string> rows;
    for (int group = 0; group < static_cast<int>(model.group_names().size()); ++group) {
        model.Apply(SettingsMenuModel::Action::Down);
    }
    // Enter each group from the top by resetting through a fresh model.
    for (int group = 0; group < static_cast<int>(model.group_names().size()); ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        REQUIRE(walker.page() == SettingsMenuModel::Page::Items);
        for (const auto& row : walker.item_rows()) {
            rows.insert(row.key);
        }
        walker.Apply(SettingsMenuModel::Action::Back);
        CHECK(walker.page() == SettingsMenuModel::Page::Groups);
    }
    // R17-3 (plan D-3): use_remote/remote_endpoint are reserved and not
    // wired (the remote gRPC provider is not instantiated in the daemon) -
    // the menu hides them. W06-9: reduce_motion/mini_x/mini_y/first_run
    // are Windows-GUI-only (mini badge position/motion + the first-run
    // wizard flag; nothing on Linux reads them), so the menu hides them
    // too. Every OTHER schema key is listed exactly once.
    const std::set<std::string> hidden = {"use_remote",    "remote_endpoint",
                                          "reduce_motion", "mini_x",
                                          "mini_y",        "first_run"};
    for (const auto& entry : SettingsStore::Schema()) {
        if (hidden.count(entry.key) != 0) {
            CHECK(rows.count(entry.key) == 0);
        } else {
            CHECK(rows.count(entry.key) == 1);
        }
    }
    CHECK(rows.size() == SettingsStore::Schema().size() - hidden.size());
    std::remove(path.c_str());
}

TEST_CASE("per-key group membership is pinned (W09-1)") {
    // The coverage case above proves every non-hidden key is listed exactly
    // once - but not WHERE. A typo in one kGroupSpecs row (or a re-introduced
    // literal-pointer compare like FR-1 at -O0) silently relocates keys to
    // the "Advanced" catch-all, and every CI leg builds optimized, so nothing
    // catches a partial mis-grouping. Pin the group list itself plus a
    // representative of every group, the whole Advanced catch-all and every
    // hidden key, all against the groups the menu build actually produced.
    const std::string path = TempConfigPath("groups");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    // (a) The group list itself, in build order (spec rows, then Advanced).
    const std::vector<std::string> pinned_names = {
        "Hotkeys",           "Speech & STT",      "Dictation behavior",
        "Cleanup & commands", "History & privacy", "Linux daemon",
        "Advanced"};
    REQUIRE(model.group_names() == pinned_names);

    // (b) Walk the menu build and map every listed key to its group.
    std::map<std::string, std::string> placed;
    for (int group = 0; group < static_cast<int>(model.group_names().size()); ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        REQUIRE(walker.page() == SettingsMenuModel::Page::Items);
        for (const auto& row : walker.item_rows()) {
            INFO("key=", row.key, " group=", pinned_names[group]);
            REQUIRE(placed.count(row.key) == 0);  // exactly once (coverage case)
            placed[row.key] = pinned_names[group];
        }
    }

    // (c) A representative of every curated group stays in that group -
    // first and last members included, so an off-by-one in a spec row is
    // caught at its edges too.
    const std::map<std::string, std::string> expected = {
        {"hotkey_ptt", "Hotkeys"},             // first key of the first group
        {"avoid_altgr_conflict", "Hotkeys"},   // last schema row the spec claims
        {"whisper_model_path", "Speech & STT"}, // first key of the spec row
        {"mic_device", "Speech & STT"},         // last key of the spec row
        {"dictation_enabled", "Dictation behavior"},
        {"release_hangover_ms", "Dictation behavior"},  // issue #25 tail window
        {"preroll_enabled", "Dictation behavior"},  // issue #47 pre-roll
        {"preroll_ms", "Dictation behavior"},       // issue #47 pre-roll window
        {"sound_volume", "Dictation behavior"},
        {"cleanup_enabled", "Cleanup & commands"},
        {"command_timeout_ms", "Cleanup & commands"},
        {"history_enabled", "History & privacy"},
        {"debug_log_transcripts", "History & privacy"},
        {"daemon_toasts", "Linux daemon"},
    };
    for (const auto& [key, group] : expected) {
        INFO("key=", key);
        REQUIRE(placed.count(key) == 1);
        CHECK(placed[key] == group);
    }

    // (d) The catch-all must hold EXACTLY the keys no spec row claims -
    // schema_version (the migration bookkeeping key: unlike the hidden
    // classes below it stays visible on Linux, and its [1,1] schema range
    // means an edit can never move it), hotkey_code (the cross-platform
    // legacy fallback, deliberately not hidden per W06-9) and the
    // quiet_speech_boost row W02-5 re-added after the spec rows were frozen.
    // A typo in ANY kGroupSpecs row relocates its key here and fails this.
    std::set<std::string> advanced;
    for (const auto& [key, group] : placed) {
        if (group == "Advanced") {
            advanced.insert(key);
        }
    }
    const std::set<std::string> pinned_advanced = {"schema_version", "hotkey_code",
                                                   "quiet_speech_boost"};
    CHECK(advanced == pinned_advanced);

    // (e) The hidden classes stay out of every group while remaining in the
    // schema (R17-3 reserved/unwired + W06-9 Windows-only; the dedicated
    // W06-9 case above pins the full contract - this ties them into the
    // same membership map).
    const std::set<std::string> hidden_keys = {"use_remote",   "remote_endpoint",
                                               "reduce_motion", "mini_x",
                                               "mini_y",       "first_run"};
    for (const std::string& key : hidden_keys) {
        INFO("key=", key);
        CHECK(placed.count(key) == 0);
    }
    std::remove(path.c_str());
}

TEST_CASE("navigation moves the cursor and stays in range") {
    const std::string path = TempConfigPath("nav");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    const int groups = static_cast<int>(model.group_names().size());
    REQUIRE(groups > 1);
    model.Apply(SettingsMenuModel::Action::Up);  // clamped at the top
    CHECK(model.group_cursor() == 0);
    model.Apply(SettingsMenuModel::Action::Down);
    CHECK(model.group_cursor() == 1);
    for (int i = 0; i < groups + 5; ++i) {
        model.Apply(SettingsMenuModel::Action::Down);
    }
    CHECK(model.group_cursor() == groups - 1);
    model.Apply(SettingsMenuModel::Action::PageUp);
    CHECK(model.group_cursor() < groups - 1);
    std::remove(path.c_str());
}

TEST_CASE("bool items toggle through Enter and mark the model dirty") {
    const std::string path = TempConfigPath("bool");
    std::remove(path.c_str());
    SettingsStore store(path);
    const bool original = store.GetBool("daemon_toasts");

    SettingsMenuModel model(store);
    // Navigate to the Linux daemon group, then to daemon_toasts.
    for (int group = 0; group < static_cast<int>(model.group_names().size()); ++group) {
        SettingsMenuModel finder(store);
        for (int step = 0; step < group; ++step) {
            finder.Apply(SettingsMenuModel::Action::Down);
        }
        finder.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(finder.item_rows().size()); ++item) {
            if (finder.item_rows()[item].key == "daemon_toasts") {
                for (int move = 0; move < item; ++move) {
                    finder.Apply(SettingsMenuModel::Action::Down);
                }
                const bool before = store.GetBool("daemon_toasts");
                finder.Apply(SettingsMenuModel::Action::Enter);
                CHECK(store.GetBool("daemon_toasts") == !before);
                CHECK(finder.dirty());
                CHECK(finder.status().find("Daemon Toasts") != std::string::npos);
                group = static_cast<int>(model.group_names().size());  // stop outer loop
                break;
            }
        }
    }
    CHECK(store.GetBool("daemon_toasts") == !original);
    std::remove(path.c_str());
}

TEST_CASE("int editor clamps to the schema range and rejects garbage") {
    const std::string path = TempConfigPath("int");
    std::remove(path.c_str());
    SettingsStore store(path);

    // Find the Speech & STT group and the stt_timeout_ms row.
    SettingsMenuModel model(store);
    bool found = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "stt_timeout_ms") {
                for (int move = 0; move < item; ++move) {
                    walker.Apply(SettingsMenuModel::Action::Down);
                }
                walker.Apply(SettingsMenuModel::Action::Enter);
                REQUIRE(walker.page() == SettingsMenuModel::Page::Editor);
                walker.SetEditorText("999999999");
                auto error = walker.CommitEditor();
                REQUIRE_FALSE(error.has_value());
                // Schema range for stt_timeout_ms is [1000, 60000].
                CHECK(store.GetInt("stt_timeout_ms") == 60000);
                walker.SetEditorText("banana");
                error = walker.CommitEditor();
                CHECK(error.has_value());
                // The invalid draft must not corrupt the store.
                CHECK(store.GetInt("stt_timeout_ms") == 60000);
                found = true;
                break;
            }
        }
    }
    CHECK(found);
    std::remove(path.c_str());
}

TEST_CASE("double editor rejects nan/inf instead of writing a JSON null (R09-1)") {
    const std::string path = TempConfigPath("nan");
    std::remove(path.c_str());
    SettingsStore store(path);

    SettingsMenuModel model(store);
    bool found = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "vad_threshold") {
                for (int move = 0; move < item; ++move) {
                    walker.Apply(SettingsMenuModel::Action::Down);
                }
                walker.Apply(SettingsMenuModel::Action::Enter);
                REQUIRE(walker.page() == SettingsMenuModel::Page::Editor);
                const double before = store.GetDouble("vad_threshold");
                // stod() parses both; without the finite check clamp(NaN)
                // is NaN, config.json gets null, the next load reverts.
                walker.SetEditorText("nan");
                auto error = walker.CommitEditor();
                CHECK(error.has_value());
                CHECK(walker.page() == SettingsMenuModel::Page::Editor);  // draft kept
                walker.SetEditorText("inf");
                error = walker.CommitEditor();
                CHECK(error.has_value());
                CHECK(store.GetDouble("vad_threshold") == before);  // store untouched
                // a finite value still commits and clamps normally.
                walker.SetEditorText("0.8");
                REQUIRE_FALSE(walker.CommitEditor().has_value());
                CHECK(store.GetDouble("vad_threshold") == doctest::Approx(0.8));
                found = true;
                break;
            }
        }
    }
    CHECK(found);
    std::remove(path.c_str());
}

TEST_CASE("editor cancel leaves the value untouched") {
    const std::string path = TempConfigPath("cancel");
    std::remove(path.c_str());
    SettingsStore store(path);
    const std::string original = store.GetString("whisper_model_path");

    SettingsMenuModel model(store);
    model.Apply(SettingsMenuModel::Action::Down);  // any group is fine; find the key
    bool found = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "whisper_model_path") {
                for (int move = 0; move < item; ++move) {
                    walker.Apply(SettingsMenuModel::Action::Down);
                }
                walker.Apply(SettingsMenuModel::Action::Enter);
                walker.SetEditorText("/new/path.bin");
                walker.Apply(SettingsMenuModel::Action::Back);
                CHECK(walker.page() == SettingsMenuModel::Page::Items);
                CHECK(store.GetString("whisper_model_path") == original);
                found = true;
                break;
            }
        }
    }
    CHECK(found);
    std::remove(path.c_str());
}

TEST_CASE("mark saved: success paths name what actually happened (FR-16/UP-N12)") {
    const std::string path = TempConfigPath("saved");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);
    CHECK_FALSE(model.dirty());

    // A live-only edit (hotkey_ptt is re-grabbed live since P1-8) reloads
    // cleanly: enter the first group, open its first item (hotkey_ptt),
    // change the text, commit.
    model.Apply(SettingsMenuModel::Action::Enter);
    model.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
    model.SetEditorText("ctrl+shift+d");
    REQUIRE_FALSE(model.CommitEditor().has_value());
    REQUIRE(model.dirty());
    CHECK(model.ChangedRestartOnlyKeys().empty());
    model.MarkSaved(true, true);
    CHECK_FALSE(model.dirty());
    CHECK(model.status().find("saved; daemon reloaded (all changed keys apply now)") !=
          std::string::npos);

    // A restart-only edit (min_hold_ms) names the key and cites E-15: find
    // its group/item index, open the editor on it, change the value.
    int found_group = -1;
    int found_item = -1;
    for (int group = 0; group < static_cast<int>(model.group_names().size()); ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "min_hold_ms") {
                found_group = group;
                found_item = item;
            }
        }
    }
    REQUIRE(found_group >= 0);
    // leave the items page first - Down on Items moves the item cursor.
    model.Apply(SettingsMenuModel::Action::Back);
    REQUIRE(model.page() == SettingsMenuModel::Page::Groups);
    for (int step = 0; step < found_group; ++step) {
        model.Apply(SettingsMenuModel::Action::Down);
    }
    model.Apply(SettingsMenuModel::Action::Enter);
    for (int item = 0; item < found_item; ++item) {
        model.Apply(SettingsMenuModel::Action::Down);
    }
    model.Apply(SettingsMenuModel::Action::Enter);  // opens the editor
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
    model.SetEditorText("500");
    REQUIRE_FALSE(model.CommitEditor().has_value());
    CHECK(model.dirty());
    const auto restart_keys = model.ChangedRestartOnlyKeys();
    REQUIRE(restart_keys.size() == 1);
    CHECK(restart_keys[0] == "min_hold_ms");
    const std::string status = model.MarkSaved(true, true);
    CHECK(status.find("restart required for: min_hold_ms") != std::string::npos);
    CHECK(status.find("(E-15)") != std::string::npos);
    CHECK_FALSE(model.dirty());
    std::remove(path.c_str());
}

TEST_CASE("mark saved: a failed save keeps the unsaved flag and says so (UP-N12)") {
    const std::string path = TempConfigPath("savefail");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);
    // dirty the model through its own edit path: group -> editor -> commit.
    model.Apply(SettingsMenuModel::Action::Enter);
    model.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
    model.SetEditorText("ctrl+d");
    REQUIRE_FALSE(model.CommitEditor().has_value());
    REQUIRE(model.dirty());
    const std::string status = model.MarkSaved(false, false);
    CHECK(status.find("save failed; changes still unsaved") != std::string::npos);
    CHECK(model.dirty());  // FR-17: the unsaved flag survives the failure
    // A later successful save still clears it.
    model.MarkSaved(true, false);
    CHECK_FALSE(model.dirty());
    CHECK(model.status().find("no daemon running") != std::string::npos);
    std::remove(path.c_str());
}

TEST_CASE("quit with unsaved changes asks first, then goes through (FR-17)") {
    const std::string path = TempConfigPath("quitchange");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);
    // clean state quits immediately
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "quit");
    // dirty state asks first
    model.Apply(SettingsMenuModel::Action::Enter);
    model.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
    model.SetEditorText("ctrl+d");
    REQUIRE_FALSE(model.CommitEditor().has_value());
    REQUIRE(model.dirty());
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "confirm-quit");
    CHECK(model.dirty());
    // the second consecutive Quit quits
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "quit");
    // navigation after the first Quit disarms the confirmation again
    model.Apply(SettingsMenuModel::Action::Back);
    model.Apply(SettingsMenuModel::Action::Enter);
    model.Apply(SettingsMenuModel::Action::Enter);
    model.SetEditorText("ctrl+e");
    REQUIRE_FALSE(model.CommitEditor().has_value());
    REQUIRE(model.dirty());
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "confirm-quit");
    (void)model.Apply(SettingsMenuModel::Action::Down);
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "confirm-quit");
    // R09-2: a save attempt also disarms the confirmation - a FAILED save
    // keeps the changes unsaved, so a later q must ask again, not quit
    // blind and discard them.
    model.MarkSaved(false, false);
    CHECK(model.dirty());
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "confirm-quit");
    // and a successful save makes the model clean, so Quit goes through.
    model.MarkSaved(true, false);
    CHECK_FALSE(model.dirty());
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "quit");
    std::remove(path.c_str());
}

TEST_CASE("UTF-8 editor: insert bytes, backspace removes one character (audit L1)") {
    const std::string path = TempConfigPath("utf8");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);
    model.SetEditorText("");

    // Feed the UTF-8 bytes of "é" (0xC3 0xA9) one byte at a time.
    model.EditorInsertByte(static_cast<char>(0xC3));
    model.EditorInsertByte(static_cast<char>(0xA9));
    // A 4-byte character: U+1F600 (0xF0 0x9F 0x98 0x80)
    model.EditorInsertByte(static_cast<char>(0xF0));
    model.EditorInsertByte(static_cast<char>(0x9F));
    model.EditorInsertByte(static_cast<char>(0x98));
    model.EditorInsertByte(static_cast<char>(0x80));
    model.EditorInsertByte('x');
    CHECK(model.editor_draft() == "\xC3\xA9\xF0\x9F\x98\x80x");

    // One backspace removes exactly one CHARACTER.
    REQUIRE(model.EditorBackspaceChar());
    CHECK(model.editor_draft() == "\xC3\xA9\xF0\x9F\x98\x80");
    REQUIRE(model.EditorBackspaceChar());
    CHECK(model.editor_draft() == "\xC3\xA9");
    REQUIRE(model.EditorBackspaceChar());
    CHECK(model.editor_draft().empty());
    CHECK_FALSE(model.EditorBackspaceChar());
    // Editing never commits by itself and never touches the store values.
    CHECK_FALSE(model.dirty());
    std::remove(path.c_str());
}

TEST_CASE("apply-mode labels mirror the daemon's live reload set (FR-16)") {
    // kink 3 (2026-12-19): the schema's hot_apply flag IS the live-reload
    // truth; LinuxKeyAppliesOnReload reads the schema (no mirror list).
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("hotkey_keysym"));
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("hotkey_ptt"));
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("daemon_toasts"));
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("inject_delay_ms"));
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("cleanup_enabled"));
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("dictation_enabled"));
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("spoken_commands_aggressive"));
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("snippet_mode"));
    // hotkey_code is Windows-VK semantics - not honored on Linux at all
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("hotkey_code"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("reduce_motion"));
    // the daemon's own reload log names these as restart-only
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("min_hold_ms"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("max_recording_ms"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("streaming_stt"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("sound_enabled"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("vad_threshold"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("whisper_model_path"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("history_max_entries"));
    // Issue #47: the pre-roll keys are engine settings - the daemon builds
    // EngineSettings at startup only, so a reload cannot flip the mic's
    // keep-open mode under a running session.
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("preroll_enabled"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("preroll_ms"));

    // and the rows actually carry the label
    const std::string path = TempConfigPath("labels");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);
    bool saw_live = false;
    bool saw_restart = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()); ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (const auto& row : walker.item_rows()) {
            saw_live = saw_live || row.linux_applies_now;
            saw_restart = saw_restart || !row.linux_applies_now;
        }
    }
    CHECK(saw_live);
    CHECK(saw_restart);
    std::remove(path.c_str());
}

TEST_CASE("keysym hint renders for hotkey_keysym and is empty elsewhere") {
    const std::string path = TempConfigPath("hint");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetInt("hotkey_keysym", 0xffe9);  // XK_Alt_L
    SettingsMenuModel model(store);

    bool found = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "hotkey_keysym") {
                for (int move = 0; move < item; ++move) {
                    walker.Apply(SettingsMenuModel::Action::Down);
                }
                const std::string hint = walker.KeysymHint();
                CHECK(hint.find("0xffe9") != std::string::npos);
                CHECK(hint.find("LeftAlt") != std::string::npos);
                found = true;
                break;
            }
        }
    }
    CHECK(found);
    // On any other row the hint is empty.
    model.Apply(SettingsMenuModel::Action::Down);
    CHECK(model.KeysymHint().empty());
    std::remove(path.c_str());
}

TEST_CASE("tail file returns the last lines in order") {
    const std::string path = TempConfigPath("tail.log");
    {
        std::ofstream file(path, std::ios::trunc);
        for (int i = 1; i <= 10; ++i) {
            file << "line " << i << "\n";
        }
    }
    const std::vector<std::string> tail = SettingsMenuModel::TailFile(path, 4);
    REQUIRE(tail.size() == 4);
    CHECK(tail[0] == "line 7");
    CHECK(tail[3] == "line 10");
    CHECK(SettingsMenuModel::TailFile("/definitely/not/here.log", 4).empty());
    std::remove(path.c_str());
}

TEST_CASE("commit rejects trailing garbage, not just unparsable text (W06-3)") {
    const std::string path = TempConfigPath("garbage");
    std::remove(path.c_str());
    SettingsStore store(path);

    // Int: stoll("60000xyz") used to commit 60000 with a plain "set"
    // status, silently swallowing the typo.
    SettingsMenuModel model(store);
    bool found = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "stt_timeout_ms") {
                for (int move = 0; move < item; ++move) {
                    walker.Apply(SettingsMenuModel::Action::Down);
                }
                walker.Apply(SettingsMenuModel::Action::Enter);
                REQUIRE(walker.page() == SettingsMenuModel::Page::Editor);
                // A clean value still commits.
                walker.SetEditorText("30000");
                REQUIRE_FALSE(walker.CommitEditor().has_value());
                REQUIRE(store.GetInt("stt_timeout_ms") == 30000);
                // Trailing garbage -> the same "invalid value" error the
                // editor shows for out-of-range/unparsable text, store
                // untouched, draft still the caller's to fix.
                walker.SetEditorText("60000xyz");
                auto error = walker.CommitEditor();
                REQUIRE(error.has_value());
                CHECK(*error == "invalid value for stt_timeout_ms");
                CHECK(store.GetInt("stt_timeout_ms") == 30000);
                walker.SetEditorText("12x3");
                error = walker.CommitEditor();
                CHECK(error.has_value());
                CHECK(store.GetInt("stt_timeout_ms") == 30000);
                // Full consumption means no trailing whitespace either.
                walker.SetEditorText("60000 ");
                error = walker.CommitEditor();
                CHECK(error.has_value());
                CHECK(store.GetInt("stt_timeout_ms") == 30000);
                found = true;
                break;
            }
        }
    }
    CHECK(found);

    // Double: "0.8junk" used to commit 0.8.
    found = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "vad_threshold") {
                for (int move = 0; move < item; ++move) {
                    walker.Apply(SettingsMenuModel::Action::Down);
                }
                walker.Apply(SettingsMenuModel::Action::Enter);
                REQUIRE(walker.page() == SettingsMenuModel::Page::Editor);
                const double before = store.GetDouble("vad_threshold");
                walker.SetEditorText("0.8junk");
                auto error = walker.CommitEditor();
                REQUIRE(error.has_value());
                CHECK(*error == "invalid value for vad_threshold");
                CHECK(store.GetDouble("vad_threshold") == before);
                walker.SetEditorText("0.8 ");
                error = walker.CommitEditor();
                CHECK(error.has_value());
                CHECK(store.GetDouble("vad_threshold") == before);
                // A clean value still commits.
                walker.SetEditorText("0.75");
                REQUIRE_FALSE(walker.CommitEditor().has_value());
                CHECK(store.GetDouble("vad_threshold") == doctest::Approx(0.75));
                found = true;
                break;
            }
        }
    }
    CHECK(found);
    std::remove(path.c_str());
}

TEST_CASE("double clamping reports the range, same shape as int clamping (W06-6)") {
    const std::string path = TempConfigPath("clampmsg");
    std::remove(path.c_str());
    SettingsStore store(path);

    SettingsMenuModel model(store);
    bool found_int = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found_int;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "stt_timeout_ms") {
                for (int move = 0; move < item; ++move) {
                    walker.Apply(SettingsMenuModel::Action::Down);
                }
                walker.Apply(SettingsMenuModel::Action::Enter);
                walker.SetEditorText("999999999");
                REQUIRE_FALSE(walker.CommitEditor().has_value());
                // The Int branch's existing message shape.
                CHECK(walker.status() == "clamped to [1000, 60000]");
                found_int = true;
                break;
            }
        }
    }
    CHECK(found_int);

    // The Double branch must behave identically: entering 5 for
    // vad_threshold (range 0.0-1.0) used to clamp silently to 1.0 with a
    // plain "set" status.
    bool found_double = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found_double;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker.item_rows().size()); ++item) {
            if (walker.item_rows()[item].key == "vad_threshold") {
                for (int move = 0; move < item; ++move) {
                    walker.Apply(SettingsMenuModel::Action::Down);
                }
                walker.Apply(SettingsMenuModel::Action::Enter);
                walker.SetEditorText("5");
                REQUIRE_FALSE(walker.CommitEditor().has_value());
                CHECK(store.GetDouble("vad_threshold") == doctest::Approx(1.0));
                CHECK(walker.status() == "clamped to [0.000, 1.000]");
                // In-range values never mention clamping.
                walker.SetEditorText("0.4");
                REQUIRE_FALSE(walker.CommitEditor().has_value());
                CHECK(walker.status() == "vad_threshold set");
                found_double = true;
                break;
            }
        }
    }
    CHECK(found_double);
    std::remove(path.c_str());
}

TEST_CASE("windows-only GUI keys stay in the schema but out of the Linux menu (W06-9)") {
    const std::string path = TempConfigPath("winkeys");
    std::remove(path.c_str());
    SettingsStore store(path);

    // The schema keeps them - it is shared with the Windows GUI, which is
    // exactly why the model filters at menu-build time instead.
    const std::set<std::string> windows_only = {"reduce_motion", "mini_x", "mini_y",
                                                "first_run"};
    std::set<std::string> schema_keys;
    for (const auto& entry : SettingsStore::Schema()) {
        schema_keys.insert(entry.key);
    }
    for (const std::string& key : windows_only) {
        CHECK(schema_keys.count(key) == 1);
    }

    // No menu group lists them.
    SettingsMenuModel model(store);
    std::set<std::string> rows;
    for (int group = 0; group < static_cast<int>(model.group_names().size()); ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (const auto& row : walker.item_rows()) {
            rows.insert(row.key);
        }
    }
    for (const std::string& key : windows_only) {
        CHECK(rows.count(key) == 0);
    }
    // The Advanced group keeps its legitimate Linux-editable keys - the
    // filter is narrow, not a blanket Advanced purge.
    CHECK(rows.count("schema_version") == 1);
    CHECK(rows.count("hotkey_code") == 1);  // cross-platform legacy fallback
    std::remove(path.c_str());
}

TEST_CASE("fit helpers and item rows fit the 80-column minimum (W06-2/W06-4/W06-8)") {
    // Head truncation marks the cut with an ellipsis and never splits a
    // UTF-8 character.
    CHECK(SettingsMenuModel::FitEllipsis("abcdef", 3) == "ab\xE2\x80\xA6");
    CHECK(SettingsMenuModel::FitEllipsis("abc", 3) == "abc");
    CHECK(SettingsMenuModel::FitEllipsis("", 3) == "");
    CHECK(SettingsMenuModel::FitEllipsis("\xC3\xA9\xC3\xA9\xC3\xA9", 3) ==
          "\xC3\xA9\xE2\x80\xA6");  // "e-acute x3" -> first char + ellipsis
    CHECK(SettingsMenuModel::FitEllipsis("abc", 0).empty());
    // Tail truncation keeps the end being typed visible.
    CHECK(SettingsMenuModel::FitEllipsisTail("abcdefgh", 4) == "\xE2\x80\xA6" "fgh");
    CHECK(SettingsMenuModel::FitEllipsisTail("ab", 4) == "ab");
    CHECK(SettingsMenuModel::FitEllipsisTail("abc", 0).empty());

    // A composed item row (longest label + a long value + marker) fits
    // the pane exactly at the advertised 80-column minimum.
    SettingsMenuModel::ItemRow row;
    row.key = "whisper_model_path";
    row.label = "Spoken Commands Aggressive";  // 26 chars: the longest label
    row.value = "/home/user/models/ggml-large-v3-turbo.bin";
    row.type = SettingsStore::Type::String;
    row.linux_applies_now = false;
    const std::string line = SettingsMenuModel::ComposeItemRow(row, true, 80);
    CHECK(DisplayCols(line) <= 80 - SettingsMenuModel::kItemPaneX);
    // The value is ellipsized BEFORE the marker, and the marker is the
    // last thing on the line - never the truncated part.
    CHECK(line.find("\xE2\x80\xA6") != std::string::npos);
    CHECK(line.compare(line.size() - 9, 9, "[restart]") == 0);
    // The marker column is aligned regardless of the label/value lengths
    // (2 cursor + 22 label + 1 + 17 value + 1 = 43 columns in).
    const std::size_t marker_at =
        DisplayCols(line.substr(0, line.find("[restart]")));
    row.value = "42";
    row.label = "Stt Timeout Ms";  // 14 chars: fits untruncated
    const std::string short_line = SettingsMenuModel::ComposeItemRow(row, false, 80);
    CHECK(DisplayCols(short_line) <= 80 - SettingsMenuModel::kItemPaneX);
    CHECK(short_line.find("\xE2\x80\xA6") == std::string::npos);  // fits untruncated
    CHECK(DisplayCols(short_line.substr(0, short_line.find("[restart]"))) == marker_at);
    CHECK(marker_at == 43);
    // The live marker fits the same budget.
    row.linux_applies_now = true;
    const std::string live_line = SettingsMenuModel::ComposeItemRow(row, true, 80);
    CHECK(live_line.compare(live_line.size() - 13, 13, "[applies now]") == 0);
    CHECK(DisplayCols(live_line) <= 80 - SettingsMenuModel::kItemPaneX);
    // Wider terminals fit too (the value column grows with the width).
    for (const int width : {100, 120, 200}) {
        CHECK(DisplayCols(SettingsMenuModel::ComposeItemRow(row, true, width)) <=
              width - SettingsMenuModel::kItemPaneX);
    }

    // W06-8: the status line truncates with an explicit ellipsis at its
    // 80-column budget (width - 1, drawn from column 1) instead of a
    // silent mid-key cut.
    const std::string e15 = "saved; live keys reloaded; restart required for: min_hold_ms, "
                            "max_recording_ms, streaming_stt, sound_volume +2 more (E-15)";
    CHECK(DisplayCols(e15) > 79);  // this message does overflow the line
    const std::string fitted = SettingsMenuModel::FitEllipsis(e15, 79);
    CHECK(DisplayCols(fitted) == 79);
    CHECK(fitted.compare(fitted.size() - 3, 3, "\xE2\x80\xA6") == 0);
}

TEST_CASE("reload from disk asks before discarding unsaved edits (W06-5)") {
    const std::string path = TempConfigPath("reloadconfirm");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    // A clean model reloads without asking.
    CHECK(model.Apply(SettingsMenuModel::Action::ReloadFromDisk) == "reload");

    // Make the model dirty through its own edit path.
    model.Apply(SettingsMenuModel::Action::Enter);
    model.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
    model.SetEditorText("ctrl+d");
    REQUIRE_FALSE(model.CommitEditor().has_value());
    REQUIRE(model.dirty());

    // The first r arms a confirmation; the second goes through (the
    // frontend then performs the actual disk reload + model rebuild).
    CHECK(model.Apply(SettingsMenuModel::Action::ReloadFromDisk) == "confirm-reload");
    CHECK(model.Apply(SettingsMenuModel::Action::ReloadFromDisk) == "reload");
    CHECK(model.dirty());  // the action itself does not clear the flag

    // Navigation disarms a pending confirmation again.
    CHECK(model.Apply(SettingsMenuModel::Action::ReloadFromDisk) == "confirm-reload");
    (void)model.Apply(SettingsMenuModel::Action::Down);
    CHECK(model.Apply(SettingsMenuModel::Action::ReloadFromDisk) == "confirm-reload");

    // One pending confirmation at a time: arming reload disarms a pending
    // quit and vice versa, so a stray keypress cannot confirm both.
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "confirm-quit");
    CHECK(model.Apply(SettingsMenuModel::Action::ReloadFromDisk) == "confirm-reload");
    CHECK(model.Apply(SettingsMenuModel::Action::Quit) == "confirm-quit");
    std::remove(path.c_str());
}
