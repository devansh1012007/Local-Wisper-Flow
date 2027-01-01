#include <doctest/doctest.h>
#include "test_env.h"

#include "core/SettingsStore.h"
#include "ui/tui/SettingsMenuModel.h"
// Issue #81: the daemon listener's learn budget pins the TUI capture window.
#include "os/LinuxHotkeyListener.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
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

// #48 (mic picker): positions a fresh model with its item cursor ON `key`'s
// row (the same walker pattern the editor tests above inline, factored once
// for the picker cases). Null when no group offers the key.
std::unique_ptr<SettingsMenuModel> FocusRow(SettingsStore& store, const std::string& key) {
    SettingsMenuModel counter(store);
    const int groups = static_cast<int>(counter.group_names().size());
    for (int group = 0; group < groups; ++group) {
        auto walker = std::make_unique<SettingsMenuModel>(store);
        for (int step = 0; step < group; ++step) {
            walker->Apply(SettingsMenuModel::Action::Down);
        }
        walker->Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(walker->item_rows().size()); ++item) {
            if (walker->item_rows()[static_cast<std::size_t>(item)].key == key) {
                for (int move = 0; move < item; ++move) {
                    walker->Apply(SettingsMenuModel::Action::Down);
                }
                return walker;
            }
        }
    }
    return nullptr;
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
            // Issue #81: action rows (the "Capture Hotkey" row) are not
            // config keys and carry no key - the coverage walk is over
            // schema keys, and the dedicated case below pins that an action
            // row can never masquerade as one.
            if (row.is_action) {
                CHECK(row.key.empty());
                continue;
            }
            rows.insert(row.key);
        }
        walker.Apply(SettingsMenuModel::Action::Back);
        CHECK(walker.page() == SettingsMenuModel::Page::Groups);
    }
    // R17-3 (plan D-3): use_remote/remote_endpoint are reserved and not
    // wired (the remote gRPC client was removed, issue #42) -
    // the menu hides them. W06-9: reduce_motion/mini_x/mini_y/first_run
    // are Windows-GUI-only (mini badge position/motion + the first-run
    // wizard flag; nothing on Linux reads them), so the menu hides them
    // too. Every OTHER schema key is listed exactly once.
    const std::set<std::string> hidden = {"use_remote",    "remote_endpoint",
                                          "reduce_motion", "mini_x",
                                          "mini_y",        "first_run",
                                          "theme"};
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
            if (row.is_action) {
                continue;  // not a config key (issue #81; see the coverage case)
            }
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
        {"silence_trim_enabled", "Dictation behavior"},  // issue #51 silence trim
        {"silence_trim_pad_ms", "Dictation behavior"},   // issue #51 trim padding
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
                                               "mini_y",       "first_run",
                                               "theme"};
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

TEST_CASE("mic picker: a device list turns the mic_device row into a selection (#48)") {
    const std::string path = TempConfigPath("picklist");
    std::remove(path.c_str());
    SettingsStore store(path);

    auto model = FocusRow(store, "mic_device");
    REQUIRE(model != nullptr);
    model->SetCaptureDevices({"USB Desk Mic", "Built-in Array"});
    REQUIRE(model->HasCaptureDevices());

    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    // System default first, then the enumerated devices in order.
    const auto& rows = model->picker_rows();
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].label == "System default");
    CHECK(rows[0].value.empty());
    CHECK(rows[1].value == "USB Desk Mic");
    CHECK(rows[2].value == "Built-in Array");
    // Cursor starts on the row matching the current mic_device (unset ->
    // the system default, row 0).
    CHECK(model->picker_cursor() == 0);
    CHECK(model->PickerSelectedValue().empty());
    std::remove(path.c_str());
}

TEST_CASE("mic picker: selecting a device writes mic_device and marks it dirty (#48)") {
    const std::string path = TempConfigPath("pickcommit");
    std::remove(path.c_str());
    SettingsStore store(path);

    auto model = FocusRow(store, "mic_device");
    REQUIRE(model != nullptr);
    model->SetCaptureDevices({"USB Desk Mic", "Built-in Array"});
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);

    // Move down to "USB Desk Mic" and commit.
    model->Apply(SettingsMenuModel::Action::Down);
    CHECK(model->picker_cursor() == 1);
    CHECK(model->PickerSelectedValue() == "USB Desk Mic");
    model->Apply(SettingsMenuModel::Action::Enter);

    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("mic_device") == "USB Desk Mic");
    CHECK(model->dirty());
    CHECK(model->status().find("USB Desk Mic") != std::string::npos);
    // #48: mic_device is hot-apply now (the daemon re-opens the capture on
    // reload), so the save flow must NOT list it as restart-only.
    CHECK(model->ChangedRestartOnlyKeys().empty());
    std::remove(path.c_str());
}

TEST_CASE("mic picker: selecting the system default clears mic_device (#48)") {
    const std::string path = TempConfigPath("pickdefault");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("mic_device", "Old Mic");

    auto model = FocusRow(store, "mic_device");
    REQUIRE(model != nullptr);
    model->SetCaptureDevices({"Old Mic", "New Mic"});
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    // The cursor starts on the row matching the CURRENT value.
    CHECK(model->picker_cursor() == 1);
    // Back up to the system default and commit: mic_device becomes "".
    model->Apply(SettingsMenuModel::Action::Up);
    CHECK(model->picker_cursor() == 0);
    model->Apply(SettingsMenuModel::Action::Enter);
    CHECK(store.GetString("mic_device").empty());
    CHECK(model->dirty());
    std::remove(path.c_str());
}

TEST_CASE("mic picker: navigation stays in range and Esc cancels without writing (#48)") {
    const std::string path = TempConfigPath("picknav");
    std::remove(path.c_str());
    SettingsStore store(path);

    auto model = FocusRow(store, "mic_device");
    REQUIRE(model != nullptr);
    model->SetCaptureDevices({"A", "B"});
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);

    // Clamped at both ends.
    model->Apply(SettingsMenuModel::Action::Up);
    CHECK(model->picker_cursor() == 0);
    for (int i = 0; i < 10; ++i) {
        model->Apply(SettingsMenuModel::Action::Down);
    }
    CHECK(model->picker_cursor() == 2);
    model->Apply(SettingsMenuModel::Action::PageUp);
    CHECK(model->picker_cursor() == 0);
    model->Apply(SettingsMenuModel::Action::PageDown);
    CHECK(model->picker_cursor() == 2);

    // Back (Esc) leaves the picker without touching the store.
    model->Apply(SettingsMenuModel::Action::Back);
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("mic_device").empty());
    CHECK_FALSE(model->dirty());
    CHECK(model->status().find("cancel") != std::string::npos);
    std::remove(path.c_str());
}

TEST_CASE("mic picker: an empty device list keeps the free-text editor fallback (#48)") {
    const std::string path = TempConfigPath("pickfallback");
    std::remove(path.c_str());
    SettingsStore store(path);

    auto model = FocusRow(store, "mic_device");
    REQUIRE(model != nullptr);
    // Light build shape: the enumeration seam returned nothing.
    REQUIRE_FALSE(model->HasCaptureDevices());

    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Editor);
    CHECK(model->status().find("no device list") != std::string::npos);
    // The free-text path still commits the exact-name contract.
    model->SetEditorText("Typed Device");
    REQUIRE_FALSE(model->CommitEditor().has_value());
    CHECK(store.GetString("mic_device") == "Typed Device");
    std::remove(path.c_str());
}

TEST_CASE("mic picker: a refreshed device list lands in the next open (#48)") {
    const std::string path = TempConfigPath("pickrefresh");
    std::remove(path.c_str());
    SettingsStore store(path);

    auto model = FocusRow(store, "mic_device");
    REQUIRE(model != nullptr);
    model->SetCaptureDevices({"A"});
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    REQUIRE(model->picker_rows().size() == 2);
    model->Apply(SettingsMenuModel::Action::Back);

    // A hotplugged microphone appears in the next picker session (the
    // frontend re-enumerates right before opening the row).
    model->SetCaptureDevices({"A", "B"});
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    REQUIRE(model->picker_rows().size() == 3);
    std::remove(path.c_str());
}

TEST_CASE("mic_device is hot-apply: the daemon reload applies a pick live (#48)") {
    // The schema flag is the TUI's single source of truth for the
    // [applies now] label and MarkSaved's restart list - #48's daemon
    // wiring (SIGHUP -> engine.SetMicDevice -> capture re-open before the
    // next dictation) makes it live.
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("mic_device"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("min_hold_ms"));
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
    // #48: mic_device reloads live too (the daemon re-opens the capture).
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("mic_device"));
    // hotkey_code is Windows-VK semantics - not honored on Linux at all
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("hotkey_code"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("reduce_motion"));
    // the daemon's own reload log names these as restart-only
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("min_hold_ms"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("max_recording_ms"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("streaming_stt"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("sound_enabled"));
    // Issue #49: vad_threshold flipped live - the daemon's SIGHUP reload
    // pushes it into the running engine (DictationEngine::SetVadThreshold),
    // so the one-click calibration's write applies without a restart.
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("vad_threshold"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("whisper_model_path"));
    CHECK_FALSE(SettingsMenuModel::LinuxKeyAppliesOnReload("history_max_entries"));
    // Issue #47/#141: the pre-roll keys went live - the daemon's SIGHUP
    // reload now calls engine.SetSettings with the fresh snapshot, which
    // rebuilds the pre-roll ring and closes rolling capture when disabled.
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("preroll_enabled"));
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("preroll_ms"));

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
                                                "first_run", "theme"};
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

TEST_CASE("hotkey capture: opens capture page when available and commits canonical chord (#85)") {
    const std::string path = TempConfigPath("hk-capture-ok");
    std::remove(path.c_str());
    SettingsStore store(path);
    auto model = FocusRow(store, "hotkey_ptt");
    REQUIRE(model != nullptr);
    model->SetHotkeyCaptureAvailable(true);
    CHECK(model->HasHotkeyCapture());

    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::HotkeyCapture);
    CHECK(model->capture_key() == "hotkey_ptt");
    CHECK_FALSE(model->capture_has_result());

    model->SetCapturedChord("Shift+Ctrl+F9");
    CHECK(model->capture_has_result());
    CHECK(model->capture_error().empty());
    CHECK(model->capture_chord() == "Ctrl+F9+Shift");
    CHECK(model->capture_warnings().empty());

    model->Apply(SettingsMenuModel::Action::Enter);
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("hotkey_ptt") == "Ctrl+F9+Shift");
    CHECK(model->dirty());
    std::remove(path.c_str());
}

TEST_CASE("hotkey capture: warns on conflict, blocks invalid chord, and allows cancel (#85)") {
    const std::string path = TempConfigPath("hk-capture-warn");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("hotkey_ptt", "Ctrl+Win");
    store.SetString("hotkey_handsfree", "Ctrl+Shift+F9");

    auto model = FocusRow(store, "hotkey_command");
    REQUIRE(model != nullptr);
    model->SetHotkeyCaptureAvailable(true);
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::HotkeyCapture);

    // Invalid chord blocks commit and keeps the capture page open.
    model->SetCapturedChord("BogusKey");
    CHECK_FALSE(model->capture_error().empty());
    model->Apply(SettingsMenuModel::Action::Enter);
    CHECK(model->page() == SettingsMenuModel::Page::HotkeyCapture);
    CHECK(store.GetString("hotkey_command").empty());
    CHECK_FALSE(model->dirty());

    // Conflicting chord surfaces warnings.
    model->SetCapturedChord("Win+Ctrl");
    CHECK(model->capture_error().empty());
    REQUIRE_FALSE(model->capture_warnings().empty());
    CHECK(model->capture_warnings()[0].kind == lwf::linuxhotkey::ConflictKind::ExistingBinding);

    // Back / Esc cancels without writing or marking dirty.
    model->Apply(SettingsMenuModel::Action::Back);
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("hotkey_command").empty());
    CHECK_FALSE(model->dirty());
    std::remove(path.c_str());
}

TEST_CASE("hotkey capture: headless fallback and switch to text editor (#85)") {
    const std::string path = TempConfigPath("hk-capture-headless");
    std::remove(path.c_str());
    SettingsStore store(path);

    // When capture is unavailable (headless), Enter opens free-text Editor.
    auto headless = FocusRow(store, "hotkey_ptt");
    REQUIRE(headless != nullptr);
    headless->SetHotkeyCaptureAvailable(false);
    headless->Apply(SettingsMenuModel::Action::Enter);
    CHECK(headless->page() == SettingsMenuModel::Page::Editor);
    CHECK(headless->status().find("no display backend") != std::string::npos);

    // When capture IS available, user can still switch to text editor.
    auto interactive = FocusRow(store, "hotkey_cancel");
    REQUIRE(interactive != nullptr);
    interactive->SetHotkeyCaptureAvailable(true);
    interactive->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(interactive->page() == SettingsMenuModel::Page::HotkeyCapture);
    interactive->SwitchCaptureToTextEditor();
    CHECK(interactive->page() == SettingsMenuModel::Page::Editor);
    CHECK_FALSE(interactive->dirty());
    std::remove(path.c_str());
}

// --- Issue #81: hotkey capture (daemon learn mode) ----------------------------
//
// The TUI cannot capture a chord itself: it asks the daemon over the trigger
// socket and polls for the outcome - the daemon's learn.status line, or with
// an older daemon hotkey_ptt changing on disk. The sender, the status reader
// and the clock are injected, and the "daemon" in these cases is a second
// SettingsStore on the same file - the model sees the write only through the
// store's own Load(), exactly the path the frontend's ConfigManager::Reload
// drives.

namespace {

using lwf::linuxplatform::LearnOutcome;

// Seeds config.json with a non-empty starting chord so "changed" can be
// told apart from "non-empty" (the factory default is empty).
std::string SeedChord(const char* tag, const std::string& chord) {
    const std::string path = TempConfigPath(tag);
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("hotkey_ptt", chord);
    REQUIRE(store.Save());
    return path;
}

// A fake daemon: its chord write is the daemon's own (SetString + Save).
class FakeDaemon {
public:
    explicit FakeDaemon(const std::string& path) : store_(path) { store_.Load(); }
    void LearnChord(const std::string& label) {
        store_.SetString("hotkey_ptt", label);
        REQUIRE(store_.Save());
    }

private:
    SettingsStore store_;
};

// A model wired for a capture: a fake sender that records its calls and
// answers a scripted refusal ("" = accepted), a fake clock the test moves
// by hand, and the daemon's learn.status line as the test scripts it
// (nullopt = no file, the shape an older daemon leaves). EnterOnCaptureRow
// drives the REAL actions (Down/Enter) to the "Capture Hotkey" row and
// presses Enter there.
class CaptureHarness {
    SettingsStore& store_;        // declared first: `model` is built from it (-Wreorder)
    std::string config_path_;     // the store's file (what the daemon rewrites)

public:
    explicit CaptureHarness(SettingsStore& store, std::string config_path = std::string())
        : store_(store), config_path_(std::move(config_path)), model(store) {
        model.SetLearnCommandSender([this] {
            ++send_calls;
            if (send_takes_ms != 0) {
                // A blocking send (a slow ack) runs on the clock too.
                now_ms += send_takes_ms;
            }
            return refusal;
        });
        model.SetLearnStatusReader([this] { return daemon_status; });
        model.SetClock([this] { return now_ms; });
    }
    // The daemon's line for a learn request it processed at `stamp_ms`.
    void DaemonWrites(std::int64_t stamp_ms, LearnOutcome outcome, std::string detail = "") {
        daemon_status = lwf::linuxplatform::LearnStatus{stamp_ms, outcome, std::move(detail)};
    }
    // The "daemon" rewrites config.json out from under the TUI: the model's
    // store keeps its last load until something reloads it.
    void ExternalWrite(const std::string& chord) {
        REQUIRE_FALSE(config_path_.empty());
        SettingsStore outside(config_path_);
        outside.Load();
        outside.SetString("hotkey_ptt", chord);
        REQUIRE(outside.Save());
    }
    void EnterOnCaptureRow() {
        ToGroups();
        const int group = GroupOfActionRow();
        REQUIRE(group >= 0);
        for (int step = 0; step < group; ++step) {
            model.Apply(SettingsMenuModel::Action::Down);
        }
        model.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(model.item_rows().size()); ++item) {
            if (model.item_rows()[static_cast<std::size_t>(item)].is_action) {
                for (int move = 0; move < item; ++move) {
                    model.Apply(SettingsMenuModel::Action::Down);
                }
                model.Apply(SettingsMenuModel::Action::Enter);
                return;
            }
        }
        REQUIRE(false);  // the group has no action row
    }
    // Walk onto the row of a config key in its group (the same walk the
    // editor tests inline) and return; the caller drives the edit.
    void FocusKey(const std::string& key) {
        ToGroups();
        const int groups = static_cast<int>(model.group_names().size());
        for (int group = 0; group < groups; ++group) {
            SettingsMenuModel walker(store_);
            for (int step = 0; step < group; ++step) {
                walker.Apply(SettingsMenuModel::Action::Down);
            }
            walker.Apply(SettingsMenuModel::Action::Enter);
            const auto& rows = walker.item_rows();
            for (int item = 0; item < static_cast<int>(rows.size()); ++item) {
                if (rows[static_cast<std::size_t>(item)].key == key) {
                    for (int step = 0; step < group; ++step) {
                        model.Apply(SettingsMenuModel::Action::Down);
                    }
                    model.Apply(SettingsMenuModel::Action::Enter);
                    for (int move = 0; move < item; ++move) {
                        model.Apply(SettingsMenuModel::Action::Down);
                    }
                    return;
                }
            }
        }
        REQUIRE(false);  // no group offers the key
    }

    SettingsMenuModel model;
    int send_calls = 0;
    std::string refusal;
    // How long the (blocking) send takes on the fake clock; 0 = instant.
    std::int64_t send_takes_ms = 0;
    // What the daemon's learn.status holds for the poll (nullopt = absent).
    std::optional<lwf::linuxplatform::LearnStatus> daemon_status;
    std::int64_t now_ms = 5'000;

private:
    void ToGroups() {
        while (model.page() != SettingsMenuModel::Page::Groups) {
            model.Apply(SettingsMenuModel::Action::Back);
        }
    }
    int GroupOfActionRow() const {
        const int groups = static_cast<int>(model.group_names().size());
        for (int group = 0; group < groups; ++group) {
            SettingsMenuModel walker(store_);
            for (int step = 0; step < group; ++step) {
                walker.Apply(SettingsMenuModel::Action::Down);
            }
            walker.Apply(SettingsMenuModel::Action::Enter);
            for (const auto& row : walker.item_rows()) {
                if (row.is_action) {
                    return group;
                }
            }
        }
        return -1;
    }
};

}  // namespace

TEST_CASE("the hotkey group offers a capture action row that is not a config key (#81)") {
    const std::string path = TempConfigPath("capturerow");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    auto rows = std::make_unique<SettingsMenuModel>(store);
    rows->Apply(SettingsMenuModel::Action::Enter);  // Hotkeys is the first group
    REQUIRE(rows->page() == SettingsMenuModel::Page::Items);
    const auto& items = rows->item_rows();
    REQUIRE(items.size() >= 3);

    // Directly under hotkey_ptt - the chord the action sets.
    CHECK(items[0].key == "hotkey_ptt");
    CHECK(items[1].is_action);
    CHECK(items[1].key.empty());
    CHECK(items[1].label == "Capture Hotkey");
    CHECK(items[1].value == "press Enter, then the new chord");

    // Exactly one action row in the whole menu.
    int action_rows = 0;
    for (int group = 0; group < static_cast<int>(model.group_names().size()); ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (const auto& row : walker.item_rows()) {
            action_rows += row.is_action ? 1 : 0;
        }
    }
    CHECK(action_rows == 1);
    std::remove(path.c_str());
}

TEST_CASE("an action row draws no apply-mode marker and fits the width (#81)") {
    SettingsMenuModel::ItemRow row;
    row.label = "Capture Hotkey";
    row.value = "set to Ctrl+K";
    row.is_action = true;
    for (const int width : {80, 120}) {
        const std::string line = SettingsMenuModel::ComposeItemRow(row, true, width);
        CHECK(DisplayCols(line) <= static_cast<std::size_t>(width));
        CHECK(line.find("[applies now]") == std::string::npos);
        CHECK(line.find("[restart]") == std::string::npos);
        CHECK(line.find("Capture Hotkey") != std::string::npos);
        CHECK(line.find("set to Ctrl+K") != std::string::npos);
    }
    // A config row on the same width still carries its marker.
    SettingsMenuModel::ItemRow config_row;
    config_row.key = "hotkey_ptt";
    config_row.label = "Hotkey Ptt";
    config_row.value = "Ctrl+K";
    config_row.linux_applies_now = true;
    CHECK(SettingsMenuModel::ComposeItemRow(config_row, true, 80).find("[applies now]") !=
          std::string::npos);
}

TEST_CASE("the capture window outlasts the daemon's learn budget (#81)") {
    // The daemon's session ends at kLearnModeTimeoutMs; the TUI must still
    // be waiting when a last-moment capture is written, or it would report
    // "no chord captured" for a chord the daemon did learn.
    CHECK(SettingsMenuModel::kHotkeyCaptureWindowMs > kLearnModeTimeoutMs);
    // ... and not by so much that an abandoned capture hangs the TUI.
    CHECK(SettingsMenuModel::kHotkeyCaptureWindowMs <= kLearnModeTimeoutMs + 2'000);
    // The daemon publishes "ended" at the budget plus its settle margin
    // (os/LinuxLearnStatus.h). That must land inside the window - with room
    // for a TUI poll interval and a daemon loop pass - or the TUI's generic
    // fallback text would always pre-empt the daemon's reason.
    constexpr std::int64_t ended_at = kLearnModeTimeoutMs + lwf::linuxplatform::kLearnSettleMs;
    CHECK(ended_at + 250 <= SettingsMenuModel::kHotkeyCaptureWindowMs);
}

TEST_CASE("begin hotkey capture sends the learn command through the injected sender (#81)") {
    const std::string path = TempConfigPath("capturebegin");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store);
    using LS = SettingsMenuModel::LearnState;

    CHECK(h.model.learn_state() == LS::Idle);
    CHECK(h.model.LearnStatusLine().empty());
    h.EnterOnCaptureRow();
    CHECK(h.send_calls == 1);
    CHECK(h.model.learn_state() == LS::Waiting);
    CHECK(h.model.learn_detail().empty());
    CHECK(h.model.LearnStatusLine().find("Press the new hotkey") == 0);
    CHECK(h.model.LearnStatusLine().find("Esc cancels") != std::string::npos);
    // The row itself shows the live state.
    const auto& items = h.model.item_rows();
    REQUIRE(items.size() >= 2);
    CHECK(items[1].is_action);
    CHECK(items[1].value == "press the new hotkey now...");
    // Waiting is not an edit: the model stays clean.
    CHECK_FALSE(h.model.dirty());
    std::remove(path.c_str());
}

TEST_CASE("a refused learn command fails the capture at once with the reason (#81)") {
    const std::string path = TempConfigPath("capturerefused");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store);
    h.refusal = "the running daemon is too old for hotkey capture (learn-hotkey) - "
                "restart it after upgrading";
    using LS = SettingsMenuModel::LearnState;

    h.EnterOnCaptureRow();
    CHECK(h.send_calls == 1);
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail() == h.refusal);
    CHECK(h.model.LearnStatusLine() == "Hotkey capture failed: " + h.refusal);
    // A failed capture never polls into a result.
    h.now_ms += SettingsMenuModel::kHotkeyCaptureWindowMs;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    std::remove(path.c_str());
}

TEST_CASE("hotkey capture is refused while settings are unsaved and never sends (#81)") {
    const std::string path = TempConfigPath("capturedirty");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store);
    using LS = SettingsMenuModel::LearnState;

    // Dirty the model through its own edit path (hotkey_handsfree is a
    // String key two rows below the action row).
    h.FocusKey("hotkey_handsfree");
    REQUIRE(h.model.item_rows()[static_cast<std::size_t>(h.model.item_cursor())].key ==
            "hotkey_handsfree");
    h.model.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(h.model.page() == SettingsMenuModel::Page::Editor);
    h.model.SetEditorText("Ctrl+H");
    REQUIRE_FALSE(h.model.CommitEditor().has_value());
    REQUIRE(h.model.dirty());

    h.model.BeginHotkeyCapture();
    CHECK(h.send_calls == 0);
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail().find("unsaved") != std::string::npos);
    // The unsaved edit is intact.
    CHECK(store.GetString("hotkey_handsfree") == "Ctrl+H");
    CHECK(h.model.dirty());
    std::remove(path.c_str());
}

TEST_CASE("poll reports learned when hotkey_ptt changed on disk (#81)") {
    const std::string path = SeedChord("capturelearned", "Ctrl+Win");
    SettingsStore store(path);
    store.Load();
    FakeDaemon daemon(path);
    CaptureHarness h(store);
    using LS = SettingsMenuModel::LearnState;

    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    const std::string before = store.GetString("hotkey_ptt");
    REQUIRE(before == "Ctrl+Win");

    // A poll over an UNCHANGED non-empty chord is not a capture.
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);

    // The daemon captures a modifier-only chord and saves it; the TUI's
    // reload path is what makes the write visible to the model.
    daemon.LearnChord("Ctrl");
    CHECK(store.GetString("hotkey_ptt") == before);  // not visible before the reload
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    store.Load();
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Learned);
    CHECK(h.model.learn_detail() == "Ctrl");
    CHECK(h.model.LearnStatusLine() == "Hotkey set to Ctrl");
    CHECK_FALSE(h.model.dirty());  // the store now matches the file

    // The rows were rebuilt from the reloaded store: the chord row and the
    // action row both show it.
    const auto& items = h.model.item_rows();
    REQUIRE(items.size() >= 2);
    CHECK(items[0].key == "hotkey_ptt");
    CHECK(items[0].value == "Ctrl");
    CHECK(items[1].value == "set to Ctrl");

    // Polling after a result is a no-op.
    h.now_ms += SettingsMenuModel::kHotkeyCaptureWindowMs;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Learned);
    std::remove(path.c_str());
}

TEST_CASE("poll fails the capture when the window passes without a change (#81)") {
    // A non-empty chord that never changes is NOT a capture either.
    const std::string path = SeedChord("capturetimeout", "Ctrl+Win");
    SettingsStore store(path);
    store.Load();
    CaptureHarness h(store);
    using LS = SettingsMenuModel::LearnState;

    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    const std::int64_t began = h.now_ms;

    // Inside the window: still waiting, however many polls.
    for (int i = 0; i < 20; ++i) {
        h.now_ms = began + i * 500;
        store.Load();
        h.model.PollHotkeyCapture();
    }
    h.now_ms = began + SettingsMenuModel::kHotkeyCaptureWindowMs - 1;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);

    h.now_ms = began + SettingsMenuModel::kHotkeyCaptureWindowMs;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail().find("no chord captured") == 0);
    CHECK(h.model.LearnStatusLine() == "Hotkey capture failed: " + h.model.learn_detail());
    CHECK(h.model.item_rows()[1].value == "failed: " + h.model.learn_detail());
    std::remove(path.c_str());
}

TEST_CASE("a change at the deadline is still a capture and an empty value never is (#81)") {
    const std::string path = TempConfigPath("captureedge");
    std::remove(path.c_str());
    SettingsStore store(path);
    REQUIRE(store.Save());
    FakeDaemon daemon(path);
    CaptureHarness h(store);
    using LS = SettingsMenuModel::LearnState;

    // (a) The daemon's write lands on the poll that also reaches the
    // deadline: the chord wins.
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    daemon.LearnChord("Ctrl+Win");
    store.Load();
    h.now_ms += SettingsMenuModel::kHotkeyCaptureWindowMs;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Learned);
    CHECK(h.model.learn_detail() == "Ctrl+Win");

    // (b) A config that reverts hotkey_ptt to empty (corrupt file -> defaults
    // on reload) is not a learned chord: the capture times out instead.
    h.now_ms += 1;
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    store.SetString("hotkey_ptt", "");
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    h.now_ms += SettingsMenuModel::kHotkeyCaptureWindowMs;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail().find("no chord captured") == 0);
    std::remove(path.c_str());
}

TEST_CASE("escape cancels a waiting capture and other actions are swallowed (#81)") {
    const std::string path = TempConfigPath("captureesc");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store);
    using LS = SettingsMenuModel::LearnState;
    using A = SettingsMenuModel::Action;

    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    REQUIRE(h.model.page() == SettingsMenuModel::Page::Items);
    const int cursor = h.model.item_cursor();

    // Navigation, Enter, Save and Quit do nothing while waiting - the menu
    // must not move under a capture the user cannot see.
    for (const A action : {A::Up, A::Down, A::PageUp, A::PageDown, A::Enter, A::Save,
                           A::ReloadFromDisk, A::Quit}) {
        const std::string reply = h.model.Apply(action);
        CHECK(h.model.learn_state() == LS::Waiting);
        CHECK(reply == h.model.LearnStatusLine());
    }
    CHECK(h.send_calls == 1);
    CHECK(h.model.item_cursor() == cursor);
    CHECK(h.model.page() == SettingsMenuModel::Page::Items);

    // Esc (Back) ends the wait on the same page.
    CHECK(h.model.Apply(A::Back) == "Hotkey capture failed: cancelled");
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail() == "cancelled");
    CHECK(h.model.page() == SettingsMenuModel::Page::Items);

    // Cancelling when nothing waits is a no-op.
    h.model.CancelHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    std::remove(path.c_str());
}

TEST_CASE("a capture result stays on the status line until the next action (#81)") {
    const std::string path = TempConfigPath("capturereset");
    std::remove(path.c_str());
    SettingsStore store(path);
    FakeDaemon daemon(path);
    CaptureHarness h(store);
    using LS = SettingsMenuModel::LearnState;

    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    daemon.LearnChord("F5");
    store.Load();
    h.model.PollHotkeyCapture();
    REQUIRE(h.model.learn_state() == LS::Learned);
    CHECK(h.model.LearnStatusLine() == "Hotkey set to F5");

    // The next action clears the result (the chord itself stays in the store
    // and on its row).
    (void)h.model.Apply(SettingsMenuModel::Action::Down);
    CHECK(h.model.learn_state() == LS::Idle);
    CHECK(h.model.LearnStatusLine().empty());
    CHECK(store.GetString("hotkey_ptt") == "F5");
    CHECK(h.model.item_rows()[1].value == "press Enter, then the new chord");

    // A new capture right after a result replaces it.
    h.model.BeginHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    std::remove(path.c_str());
}

TEST_CASE("a config write made outside the TUI before the capture is not its chord (#81)") {
    // The daemon rewrites config.json - and so does anything else with
    // write access to it. The TUI's store only knows the file as of its
    // last load; the capture's baseline used to come from there while the
    // polls compared against a freshly reloaded file, so an outside write
    // made since that load read as the capture's chord (and a later F2
    // would have written the stale chord back over it).
    const std::string path = SeedChord("captureexternal", "Ctrl+Win");
    SettingsStore store(path);
    store.Load();  // the TUI loaded "Ctrl+Win"
    REQUIRE(store.GetString("hotkey_ptt") == "Ctrl+Win");
    CaptureHarness h(store, path);
    using LS = SettingsMenuModel::LearnState;

    // Something outside the TUI changes the chord BEFORE the capture.
    h.ExternalWrite("F9");
    CHECK(store.GetString("hotkey_ptt") == "Ctrl+Win");  // invisible until a reload

    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    // The capture re-read the file first: the baseline is what the daemon
    // will rewrite, the store no longer holds the stale chord (so F2
    // cannot write it back), the row shows it, and nothing is dirty.
    CHECK(store.GetString("hotkey_ptt") == "F9");
    CHECK(h.model.item_rows()[0].key == "hotkey_ptt");
    CHECK(h.model.item_rows()[0].value == "F9");
    CHECK_FALSE(h.model.dirty());

    // The frontend's first poll (reload, then poll): nothing changed since
    // the baseline, so the capture is still waiting.
    store.Load();
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);

    // The window then runs its course as a capture with no chord.
    h.now_ms += SettingsMenuModel::kHotkeyCaptureWindowMs;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    std::remove(path.c_str());
}

TEST_CASE("a slow learn send does not consume the capture window (#81)") {
    const std::string path = TempConfigPath("captureslow");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store, path);
    using LS = SettingsMenuModel::LearnState;
    constexpr std::int64_t window = SettingsMenuModel::kHotkeyCaptureWindowMs;

    // (1) The daemon takes 4 s to ack. The window must start when the
    // (blocking) send returns, not when it was called - no status line is
    // involved, so this is the deadline itself.
    h.send_takes_ms = 4'000;
    const std::int64_t send_started = h.now_ms;
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    const std::int64_t send_returned = h.now_ms;
    CHECK(send_returned == send_started + 4'000);

    // send_started + window used to BE the deadline; it is now 4 s inside
    // the window.
    h.now_ms = send_started + window;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    h.now_ms = send_returned + window - 1;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    h.now_ms = send_returned + window;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail().find("no chord captured") == 0);

    // (2) The send stamp is taken BEFORE the send: the daemon may process
    // the request and write the outcome while the ack is still slow, and
    // that line belongs to this capture (a stamp taken after the send
    // would reject it as an earlier capture's).
    (void)h.model.Apply(SettingsMenuModel::Action::Down);
    REQUIRE(h.model.learn_state() == LS::Idle);
    h.now_ms += 1;
    const std::int64_t second_started = h.now_ms;
    h.DaemonWrites(second_started + 100, LearnOutcome::Ended);
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    REQUIRE(h.now_ms == second_started + 4'000);
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail() == "capture ended without a chord");
    std::remove(path.c_str());
}

TEST_CASE("the daemon's captured line is learned even when the chord on disk is unchanged (#81)") {
    // Pressing the CURRENT chord again captures it: the daemon saves the
    // same label, hotkey_ptt never changes, and only the status line can
    // tell the TUI that this was a capture.
    const std::string path = SeedChord("capturessame", "Ctrl+K");
    SettingsStore store(path);
    store.Load();
    CaptureHarness h(store, path);
    using LS = SettingsMenuModel::LearnState;

    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);

    // Without a status line the unchanged chord is (honestly) not a capture.
    store.Load();
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);

    h.DaemonWrites(h.now_ms, LearnOutcome::Captured, "Ctrl+K");
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Learned);
    CHECK(h.model.learn_detail() == "Ctrl+K");
    CHECK(h.model.LearnStatusLine() == "Hotkey set to Ctrl+K");
    CHECK(h.model.item_rows()[1].value == "set to Ctrl+K");
    std::remove(path.c_str());
}

TEST_CASE("a status line counts only when it is stamped for this capture (#81)") {
    const std::string path = TempConfigPath("capturestamp");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store, path);
    using LS = SettingsMenuModel::LearnState;
    constexpr std::int64_t window = SettingsMenuModel::kHotkeyCaptureWindowMs;

    // (a) The outcome a PREVIOUS capture left in the file is stamped before
    // this send: it ends nothing, whatever it says.
    h.DaemonWrites(h.now_ms - 1, LearnOutcome::Ended);
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    h.DaemonWrites(h.now_ms - 1, LearnOutcome::Captured, "F5");
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    h.DaemonWrites(h.now_ms - 1, LearnOutcome::Ignored, "built without X11");
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    // No fresh line ever comes: the TUI's own window ends the capture with
    // the fallback text.
    h.now_ms += window;
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail().find("no chord captured") == 0);

    // (b) Stamped at the very millisecond of the send: this capture's.
    h.now_ms += 1;
    h.DaemonWrites(h.now_ms, LearnOutcome::Ended);
    h.model.Apply(SettingsMenuModel::Action::Down);
    REQUIRE(h.model.learn_state() == LS::Idle);
    h.EnterOnCaptureRow();  // the model stamps at h.now_ms
    REQUIRE(h.model.learn_state() == LS::Waiting);
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail() == "capture ended without a chord");
    CHECK(h.model.LearnStatusLine() == "Hotkey capture failed: capture ended without a chord");
    CHECK(h.model.item_rows()[1].value == "failed: capture ended without a chord");

    // (c) Every other outcome, with the exact text the TUI shows.
    struct Case {
        LearnOutcome outcome;
        const char* detail;
        const char* expected;
    };
    const Case cases[] = {
        {LearnOutcome::Ignored, "the X11 hotkey worker is not running",
         "the X11 hotkey worker is not running"},
        {LearnOutcome::Ignored, "built without X11", "built without X11"},
        {LearnOutcome::Cancelled, "", "cancelled"},
        {LearnOutcome::TimedOut, "", "no chord captured (the learn session timed out)"},
    };
    for (const Case& c : cases) {
        (void)h.model.Apply(SettingsMenuModel::Action::Down);  // a result ends at the next action
        REQUIRE(h.model.learn_state() == LS::Idle);
        h.now_ms += 1;
        h.DaemonWrites(h.now_ms + 5, c.outcome, c.detail);  // stamped after the send
        h.EnterOnCaptureRow();
        REQUIRE(h.model.learn_state() == LS::Waiting);
        h.model.PollHotkeyCapture();
        CHECK(h.model.learn_state() == LS::Failed);
        CHECK(h.model.learn_detail() == c.expected);
        CHECK(h.model.LearnStatusLine() == std::string("Hotkey capture failed: ") + c.expected);
    }
    std::remove(path.c_str());
}

TEST_CASE("the waiting hint renders the listener's hold and budget from their constants (#81)") {
    const std::string path = TempConfigPath("capturehint");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store, path);

    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Waiting);

    // The same rule the model uses: whole seconds as "N s", otherwise the
    // exact figure in milliseconds. Built from the listener's constants, so
    // a literal in the model ("0.6 s", "10 s") can no longer pass.
    const auto rendered = [](std::int64_t ms) {
        return ms % 1000 == 0 ? std::to_string(ms / 1000) + " s" : std::to_string(ms) + " ms";
    };
    const std::string hint = h.model.LearnStatusLine();
    CHECK(hint ==
          "Press the new hotkey (or a modifier held " + rendered(kModifierOnlyHoldMs) +
              "); Esc cancels; " + rendered(kLearnModeTimeoutMs) + " timeout");
    // The hint fits an 80-column terminal uncut: the status line is drawn
    // into width - 1 columns and the old 110-column text lost its end.
    CHECK(hint.size() <= 79);  // the width - 1 budget of an 80-column terminal
    CHECK(SettingsMenuModel::FitEllipsis(hint, 79) == hint);
    CHECK(hint.find("Esc cancels") != std::string::npos);
    CHECK(hint.find("timeout") != std::string::npos);
    // The daemon's budget and the hold are the listener's, not the TUI's.
    CHECK(kModifierOnlyHoldMs > 0);
    CHECK(kModifierOnlyHoldMs < kLearnModeTimeoutMs);
    std::remove(path.c_str());
}

TEST_CASE("an escape under the keyboard grab ends the wait on the next poll (#81)") {
    const std::string path = TempConfigPath("captureescdaemon");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store, path);
    using LS = SettingsMenuModel::LearnState;
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    const std::int64_t sent = h.now_ms;
    // Escape 200 ms in: the daemon publishes `ended` one pass later - far
    // from the 10 s budget the old daemon waited for.
    h.now_ms = sent + 250;
    h.DaemonWrites(sent + 10, LearnOutcome::Ended);
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Failed);
    CHECK(h.model.learn_detail() == "capture ended without a chord");
    std::remove(path.c_str());
}

TEST_CASE("a status line stamped beyond the capture window is not this capture's (#81)") {
    const std::string path = TempConfigPath("capturewindow");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store, path);
    using LS = SettingsMenuModel::LearnState;
    constexpr std::int64_t window = SettingsMenuModel::kHotkeyCaptureWindowMs;
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    const std::int64_t sent = h.now_ms;
    // A line from before a reboot: its stamp is the old boot's uptime, far
    // beyond anything this boot can stamp inside the window.
    h.DaemonWrites(sent + window + 1, LearnOutcome::Captured, "F5");
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Waiting);
    // The window's last millisecond still counts.
    h.DaemonWrites(sent + window, LearnOutcome::Captured, "F5");
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Learned);
    CHECK(h.model.learn_detail() == "F5");
    std::remove(path.c_str());
}

TEST_CASE("the captured line reloads the chord the daemon saved (#81)") {
    const std::string path = SeedChord("capturereload", "Ctrl+Win");
    SettingsStore store(path);
    store.Load();
    CaptureHarness h(store, path);
    using LS = SettingsMenuModel::LearnState;
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == LS::Waiting);
    // The daemon saved F9 AFTER the frontend's reload for this poll: the
    // store still holds the old chord while the status line says captured.
    h.ExternalWrite("F9");
    REQUIRE(store.GetString("hotkey_ptt") == "Ctrl+Win");
    h.DaemonWrites(h.now_ms, LearnOutcome::Captured, "F9");
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Learned);
    CHECK(h.model.learn_detail() == "F9");
    // The store now holds the saved chord, so a later F2 cannot write the
    // old one back, and the row shows it.
    CHECK(store.GetString("hotkey_ptt") == "F9");
    CHECK(h.model.item_rows()[0].value == "F9");
    CHECK_FALSE(h.model.dirty());
    std::remove(path.c_str());
}

// --- Workstream A.4: cloud STT provider picker ------------------------------

TEST_CASE("stt_provider picker lists all 4 providers with env-var hints and marks dirty") {
    const std::string path = TempConfigPath("sttpicker");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("stt_provider", "local");
    store.SetBool("stt_consent_accepted", false);

    auto model = FocusRow(store, "stt_provider");
    REQUIRE(model != nullptr);
    model->SetEnvChecker([](const char* name) {
        const std::string n(name);
        return n == "GNANI_API_KEY" || n == "META_MODEL_API_KEY";
    });

    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    CHECK(model->picker_kind() == SettingsMenuModel::PickerKind::SttProvider);

    const auto& rows = model->picker_rows();
    REQUIRE(rows.size() == 4);
    CHECK(rows[0].value == "local");
    CHECK(rows[0].label == "local (on-device)");
    CHECK(rows[1].value == "gnani");
    CHECK(rows[1].label == "gnani (GNANI_API_KEY: set)");
    CHECK(rows[2].value == "elevenlabs");
    CHECK(rows[2].label == "elevenlabs (ELEVENLABS_API_KEY: not set)");
    CHECK(rows[3].value == "muse");
    CHECK(rows[3].label == "muse (META_MODEL_API_KEY: set)");

    // Select elevenlabs (missing key & consent) -> writes store, marks dirty, reminds user.
    model->Apply(SettingsMenuModel::Action::Down);
    model->Apply(SettingsMenuModel::Action::Down);
    CHECK(model->PickerSelectedValue() == "elevenlabs");
    model->Apply(SettingsMenuModel::Action::Enter);

    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("stt_provider") == "elevenlabs");
    CHECK(model->dirty());
    CHECK(model->status().find("stt_consent_accepted") != std::string::npos);
    CHECK(model->status().find("ELEVENLABS_API_KEY") != std::string::npos);
    CHECK(model->status().find("restart") != std::string::npos);

    // Re-opening starts on the active provider; Esc cancels without changing it.
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    CHECK(model->picker_cursor() == 2);
    model->Apply(SettingsMenuModel::Action::Up);
    model->Apply(SettingsMenuModel::Action::Back);
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("stt_provider") == "elevenlabs");
    CHECK(model->status().find("provider pick cancelled") != std::string::npos);
    std::remove(path.c_str());
}

// --- Workstream B: hotkey presets, quick clear/default & conflict indicator --

TEST_CASE("hotkey presets cover all 5 roles with custom/clear/default sentinels") {
    const std::vector<std::string> keys = {
        "hotkey_ptt", "hotkey_handsfree", "hotkey_cancel", "hotkey_command", "hotkey_paste_last",
    };
    for (const std::string& key : keys) {
        const auto presets = SettingsMenuModel::HotkeyPresetsForKey(key);
        REQUIRE(presets.size() >= 6);
        CHECK(presets[presets.size() - 3].value == SettingsMenuModel::kPresetCustom);
        CHECK(presets[presets.size() - 2].value == SettingsMenuModel::kPresetClear);
        CHECK(presets[presets.size() - 1].value == SettingsMenuModel::kPresetDefault);
    }
}

TEST_CASE("hotkey quick switching: presets, clear, default, and capture-to-presets") {
    const std::string path = TempConfigPath("hotkeyswitch");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("hotkey_ptt", "Ctrl+Win");
    store.SetString("hotkey_cancel", "Escape");

    // Open presets directly from Items via 'p' (OpenPresets).
    auto model = FocusRow(store, "hotkey_ptt");
    REQUIRE(model != nullptr);
    model->Apply(SettingsMenuModel::Action::OpenPresets);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    CHECK(model->picker_kind() == SettingsMenuModel::PickerKind::HotkeyPreset);
    CHECK(model->picker_key() == "hotkey_ptt");
    // Pick row 0 ("RightAlt").
    model->Apply(SettingsMenuModel::Action::Enter);
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("hotkey_ptt") == "RightAlt");
    CHECK(model->dirty());

    // Quick clear ('c') unbinds hotkey_ptt.
    model->Apply(SettingsMenuModel::Action::ClearBinding);
    CHECK(store.GetString("hotkey_ptt").empty());
    CHECK(model->status().find("cleared") != std::string::npos);

    // Quick default ('d') restores the schema default ("" for hotkey_ptt, "Escape" for hotkey_cancel).
    model->Apply(SettingsMenuModel::Action::ResetDefault);
    CHECK(store.GetString("hotkey_ptt").empty());
    CHECK(model->status().find("default") != std::string::npos);

    auto cancel_model = FocusRow(store, "hotkey_cancel");
    REQUIRE(cancel_model != nullptr);
    cancel_model->Apply(SettingsMenuModel::Action::ClearBinding);
    CHECK(store.GetString("hotkey_cancel").empty());
    cancel_model->Apply(SettingsMenuModel::Action::ResetDefault);
    CHECK(store.GetString("hotkey_cancel") == "Escape");

    // From HotkeyCapture -> OpenPresets -> Type custom chord... opens Editor.
    model->SetHotkeyCaptureAvailable(true);
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::HotkeyCapture);
    CHECK(model->status().find("c/Enter") == std::string::npos);
    CHECK(model->status().find("c clear") != std::string::npos);
    model->Apply(SettingsMenuModel::Action::OpenPresets);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    CHECK(model->picker_kind() == SettingsMenuModel::PickerKind::HotkeyPreset);
    const int custom_idx = static_cast<int>(model->picker_rows().size()) - 3;
    for (int i = 0; i < custom_idx; ++i) {
        model->Apply(SettingsMenuModel::Action::Down);
    }
    model->Apply(SettingsMenuModel::Action::Enter);
    CHECK(model->page() == SettingsMenuModel::Page::Editor);

    // Clear and default also work from inside HotkeyCapture.
    model->Apply(SettingsMenuModel::Action::Back);
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::HotkeyCapture);
    model->Apply(SettingsMenuModel::Action::ClearBinding);
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("hotkey_ptt").empty());

    store.SetString("hotkey_cancel", "F12");
    cancel_model->SetHotkeyCaptureAvailable(true);
    cancel_model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(cancel_model->page() == SettingsMenuModel::Page::HotkeyCapture);
    cancel_model->Apply(SettingsMenuModel::Action::ResetDefault);
    CHECK(cancel_model->page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("hotkey_cancel") == "Escape");
    std::remove(path.c_str());
}

TEST_CASE("inline hotkey conflict indicator flags colliding roles and fits 80 cols") {
    const std::string path = TempConfigPath("hotkeyconflict");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("hotkey_ptt", "Ctrl+Shift+Space");
    store.SetString("hotkey_handsfree", "ctrl+shift+space");
    store.SetString("hotkey_cancel", "Escape");

    auto model = FocusRow(store, "hotkey_ptt");
    REQUIRE(model != nullptr);
    bool found_ptt = false;
    bool found_hf = false;
    bool found_cancel = false;
    for (const auto& row : model->item_rows()) {
        if (row.key == "hotkey_ptt") {
            found_ptt = true;
            CHECK(row.value == "Ctrl+Shift+Space");  // value unchanged
            CHECK(row.has_conflict);
            CHECK(row.conflict_note.find("hotkey_handsfree") != std::string::npos);
            const std::string composed = SettingsMenuModel::ComposeItemRow(row, true, 80);
            CHECK(composed.find("[!]") != std::string::npos);
            CHECK(DisplayCols(composed) <= 80u);
        } else if (row.key == "hotkey_handsfree") {
            found_hf = true;
            CHECK(row.has_conflict);
            CHECK(row.conflict_note.find("hotkey_ptt") != std::string::npos);
        } else if (row.key == "hotkey_cancel") {
            found_cancel = true;
            CHECK_FALSE(row.has_conflict);
            CHECK(row.conflict_note.empty());
        }
    }
    CHECK(found_ptt);
    CHECK(found_hf);
    CHECK(found_cancel);
        // Clearing one colliding role removes the conflict on both; empty bindings never collide.
    model->Apply(SettingsMenuModel::Action::ClearBinding);
    for (const auto& row : model->item_rows()) {
        if (row.key == "hotkey_ptt" || row.key == "hotkey_handsfree" ||
            row.key == "hotkey_command" || row.key == "hotkey_paste_last") {
            CHECK_FALSE(row.has_conflict);
        }
    }
    std::remove(path.c_str());
}

// --- Workstream C.5: RestartDaemon & unsaved-changes guard -------------------

TEST_CASE("RestartDaemon invokes callback directly when clean and degrades when unset") {
    const std::string path = TempConfigPath("restartclean");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    // Without callback: honest degrade.
    CHECK_FALSE(model.HasRestartFn());
    const std::string unavailable = model.Apply(SettingsMenuModel::Action::RestartDaemon);
    CHECK(unavailable.find("not available") != std::string::npos);
    CHECK(model.page() == SettingsMenuModel::Page::Groups);

    // With callback while clean: invokes immediately.
    int calls = 0;
    model.SetRestartFn([&calls]() -> std::pair<bool, std::string> {
        ++calls;
        return {true, "daemon restarted via systemd"};
    });
    CHECK(model.HasRestartFn());
    const std::string msg = model.Apply(SettingsMenuModel::Action::RestartDaemon);
    CHECK(calls == 1);
    CHECK(msg == "daemon restarted via systemd");
    CHECK(model.status() == "daemon restarted via systemd");
    CHECK(model.page() == SettingsMenuModel::Page::Groups);
    std::remove(path.c_str());
}

TEST_CASE("RestartDaemon with unsaved changes prompts ConfirmRestart (cancel/discard/save)") {
    const std::string path = TempConfigPath("restartdirty");
    std::remove(path.c_str());
    SettingsStore store(path);
    auto model = FocusRow(store, "hotkey_ptt");
    REQUIRE(model != nullptr);

    int calls = 0;
    model->SetRestartFn([&calls]() -> std::pair<bool, std::string> {
        ++calls;
        return {true, "restarted ok"};
    });

    // Dirty the model via ClearBinding.
    model->Apply(SettingsMenuModel::Action::ClearBinding);
    REQUIRE(model->dirty());

    // First RestartDaemon enters ConfirmRestart without invoking callback.
    CHECK(model->Apply(SettingsMenuModel::Action::RestartDaemon) == "confirm-restart");
    CHECK(model->page() == SettingsMenuModel::Page::ConfirmRestart);
    CHECK(calls == 0);

    // Esc cancels, preserves dirty and returns to Items.
    model->Apply(SettingsMenuModel::Action::Back);
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(model->dirty());
    CHECK(calls == 0);

    // Save failure keeps dirty and does not invoke callback.
    CHECK(model->Apply(SettingsMenuModel::Action::RestartDaemon) == "confirm-restart");
    const std::string fail_msg = model->ResolveConfirmRestart(false);
    CHECK(fail_msg.find("save failed") != std::string::npos);
    CHECK(model->page() == SettingsMenuModel::Page::ConfirmRestart);
    CHECK(model->dirty());
    CHECK(calls == 0);

    // Save success invokes callback and leaves ConfirmRestart.
    model->MarkSaved(true, false);
    const std::string ok_msg = model->ResolveConfirmRestart(true);
    CHECK(ok_msg == "restarted ok");
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(calls == 1);

    // Discard & Restart clears dirty and invokes callback.
    model->Apply(SettingsMenuModel::Action::ClearBinding);
    REQUIRE(model->dirty());
    CHECK(model->Apply(SettingsMenuModel::Action::RestartDaemon) == "confirm-restart");
    const std::string discard_msg = model->DiscardAndRestart();
    CHECK(discard_msg == "restarted ok");
    CHECK_FALSE(model->dirty());
    CHECK(model->page() == SettingsMenuModel::Page::Items);
    CHECK(calls == 2);
    std::remove(path.c_str());
}

TEST_CASE("TUI mic picker quick-open (m), live hotplug refresh (r), and text fallback (t)") {
    const std::string path = TempConfigPath("micquick");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);
    model.SetCaptureDevices({"Built-in Audio Analog Stereo", "USB PnP Sound Device Mono"});

    REQUIRE(model.page() == SettingsMenuModel::Page::Groups);
    model.Apply(SettingsMenuModel::Action::OpenMicPicker);
    REQUIRE(model.page() == SettingsMenuModel::Page::Picker);
    CHECK(model.picker_kind() == SettingsMenuModel::PickerKind::MicDevice);
    REQUIRE(model.picker_rows().size() == 3);

    model.Apply(SettingsMenuModel::Action::Down);
    model.Apply(SettingsMenuModel::Action::Down);
    CHECK(model.PickerSelectedValue() == "USB PnP Sound Device Mono");

    const std::string refresh_msg = model.RefreshDevicePicker(
        {"Built-in Audio Analog Stereo", "Bluetooth Headset", "USB PnP Sound Device Mono"});
    CHECK(refresh_msg.find("3 capture device(s)") != std::string::npos);
    REQUIRE(model.picker_rows().size() == 4);
    CHECK(model.PickerSelectedValue() == "USB PnP Sound Device Mono");

    model.RefreshDevicePicker({"Built-in Audio Analog Stereo"});
    CHECK(model.picker_cursor() == 0);
    CHECK(model.PickerSelectedValue().empty());

    model.SwitchMicPickerToTextEditor();
    CHECK(model.page() == SettingsMenuModel::Page::Editor);
    model.SetEditorText("Custom USB Mic");
    CHECK_FALSE(model.CommitEditor().has_value());
    CHECK(store.GetString("mic_device") == "Custom USB Mic");

    model.SetCaptureDevices({});
    model.Apply(SettingsMenuModel::Action::OpenMicPicker);
    CHECK(model.page() == SettingsMenuModel::Page::Editor);
    CHECK(model.editor_draft() == "Custom USB Mic");

    std::remove(path.c_str());
}

TEST_CASE("TUI API Keys editor saves to secret store without dirtying config.json") {
    SettingsStore store("/tmp/lwf_tui_test_unused.json");
    SettingsMenuModel model(store);

    std::map<std::string, std::string> stored;
    model.SetSecretCallbacks(
        [&](const std::string& key) -> std::string {
            auto it = stored.find(key);
            return it == stored.end() ? std::string() : it->second;
        },
        [&](const std::string& key, const std::string& val) -> bool {
            if (val.empty()) {
                stored.erase(key);
            } else {
                stored[key] = val;
            }
            return true;
        });

    model.Apply(SettingsMenuModel::Action::OpenApiKeys);
    REQUIRE(model.page() == SettingsMenuModel::Page::Picker);
    REQUIRE(model.picker_kind() == SettingsMenuModel::PickerKind::ApiKey);
    REQUIRE(model.picker_rows().size() == 4);

    model.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
    CHECK(model.editor_masked());
    CHECK(model.editor_key() == "GNANI_API_KEY");

    model.SetEditorText("test-gnani-key-7777");
    const auto err = model.CommitEditor();
    CHECK_FALSE(err.has_value());
    CHECK(stored["GNANI_API_KEY"] == "test-gnani-key-7777");
    CHECK_FALSE(model.dirty());
    CHECK(model.page() == SettingsMenuModel::Page::Picker);
    CHECK(model.picker_rows()[0].label.find("****7777") != std::string::npos);
}

TEST_CASE("Capture Hotkey row falls back to TUI capture/presets when daemon learn is unavailable") {
    SettingsStore store("/tmp/lwf_tui_test_unused.json");
    SettingsMenuModel model(store);

    model.SetDaemonLearnAvailable(false);
    model.SetHotkeyCaptureAvailable(false);

    bool opened_hotkeys = false;
    for (std::size_t i = 0; i < model.group_names().size(); ++i) {
        if (model.group_names()[i] == "Hotkeys") {
            while (model.group_cursor() < static_cast<int>(i)) {
                model.Apply(SettingsMenuModel::Action::Down);
            }
            model.Apply(SettingsMenuModel::Action::Enter);
            opened_hotkeys = true;
            break;
        }
    }
    REQUIRE(opened_hotkeys);
    REQUIRE(model.item_rows().size() > 1);
    REQUIRE(model.item_rows()[1].label == "Capture Hotkey");
    CHECK(model.item_rows()[1].value.find("preset") != std::string::npos);

    model.Apply(SettingsMenuModel::Action::Down);
    model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(model.page() == SettingsMenuModel::Page::Picker);
    CHECK(model.picker_kind() == SettingsMenuModel::PickerKind::HotkeyPreset);
    CHECK(model.picker_key() == "hotkey_ptt");

    model.Apply(SettingsMenuModel::Action::Back);
    model.SetHotkeyCaptureAvailable(true);
    model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(model.page() == SettingsMenuModel::Page::HotkeyCapture);
    CHECK(model.capture_key() == "hotkey_ptt");
}

TEST_CASE("TUI cleanup prompt manager selects presets and adds/edits/deletes custom prompts") {
    const std::string path = TempConfigPath("cleanup_prompts");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    lwf::prompts::CleanupPromptStore mem_store;
    int save_calls = 0;
    model.SetCleanupPromptCallbacks(
        [&]() { return mem_store; },
        [&](const lwf::prompts::CleanupPromptStore& updated, std::string&) {
            mem_store = updated;
            ++save_calls;
            return true;
        });

    model.Apply(SettingsMenuModel::Action::OpenCleanupPrompts);
    REQUIRE(model.page() == SettingsMenuModel::Page::Picker);
    REQUIRE(model.picker_kind() == SettingsMenuModel::PickerKind::CleanupPrompt);
    const std::size_t initial_rows = model.picker_rows().size();
    REQUIRE(initial_rows == lwf::prompts::BuiltInPrompts().size() + 1);

    // Move to "concise" and activate it.
    model.Apply(SettingsMenuModel::Action::Down);
    model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(mem_store.active_id == "concise");
    CHECK(save_calls == 1);
    CHECK_FALSE(model.dirty());  // never dirties config.json

    // Navigate to "+ Add new custom cleanup prompt..." (last row).
    for (std::size_t i = 0; i < initial_rows; ++i) {
        model.Apply(SettingsMenuModel::Action::Down);
    }
    REQUIRE(model.PickerSelectedValue() == SettingsMenuModel::kPromptAddNew);
    model.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);

    // Step 1: name
    for (char c : std::string("Email Reply")) {
        model.EditorInsertByte(c);
    }
    REQUIRE_FALSE(model.CommitEditor().has_value());
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);

    // Step 2: prompt text
    for (char c : std::string("Format as a polite email reply.")) {
        model.EditorInsertByte(c);
    }
    REQUIRE_FALSE(model.CommitEditor().has_value());
    REQUIRE(model.page() == SettingsMenuModel::Page::Picker);
    CHECK(mem_store.custom.size() == 1);
    CHECK(lwf::prompts::ActivePromptName(mem_store) == "Email Reply");
    CHECK(lwf::prompts::ActivePromptText(mem_store) == "Format as a polite email reply.");
    CHECK(save_calls == 2);

    // Edit the newly added active custom prompt.
    model.Apply(SettingsMenuModel::Action::EditPrompt);
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
    model.EditorInsertByte(' ');
    model.EditorInsertByte('!');
    REQUIRE_FALSE(model.CommitEditor().has_value());
    CHECK(lwf::prompts::ActivePromptText(mem_store) == "Format as a polite email reply. !");
    CHECK(save_calls == 3);

    // Delete the custom prompt -> resets active to default.
    model.Apply(SettingsMenuModel::Action::DeletePrompt);
    CHECK(mem_store.custom.empty());
    CHECK(mem_store.active_id == "default");
    CHECK(save_calls == 4);
}

TEST_CASE("TUI language picker: provider-aware options, refresh, and custom code entry") {
    SettingsStore store("");
    SettingsMenuModel model(store);

    int fetch_calls = 0;
    std::string last_provider;
    model.SetLanguageFetchFn([&](const std::string& provider) {
        ++fetch_calls;
        last_provider = provider;
        lwf::stt::ProviderLanguageList list;
        list.provider = provider;
        list.settings_key = lwf::stt::LanguageSettingsKeyForProvider(provider);
        list.fetched_from_api = (provider != "local");
        list.api_key_present = (provider != "local");
        if (provider == "local") {
            list.options = {{"auto", "Auto-detect (default)"}, {"en", "English"}};
            list.status_note = "Local Whisper default";
        } else if (provider == "elevenlabs") {
            list.options = {{"auto", "Auto-detect (default)"}, {"en", "English"}, {"hi", "Hindi"}};
            list.status_note = "Loaded from ElevenLabs API (2 languages)";
        } else {
            list.options = {{"indic-auto", "Indic Auto-detect (default)"}, {"hi-IN", "Hindi"}};
            list.status_note = "Loaded from provider API";
        }
        return list;
    });

    // Local default: OpenLanguagePicker targets whisper_language.
    store.SetString("stt_provider", "local");
    model.Apply(SettingsMenuModel::Action::OpenLanguagePicker);
    CHECK(model.page() == SettingsMenuModel::Page::Picker);
    CHECK(model.picker_kind() == SettingsMenuModel::PickerKind::Language);
    CHECK(model.picker_key() == "whisper_language");
    CHECK(last_provider == "local");
    CHECK(fetch_calls == 1);
    REQUIRE(model.picker_rows().size() == 3);  // auto, en, Custom
    CHECK(model.picker_rows().back().value == SettingsMenuModel::kLanguageCustom);

    // Select custom option -> transitions to Page::Editor and commits custom code.
    model.Apply(SettingsMenuModel::Action::Down);
    model.Apply(SettingsMenuModel::Action::Down);
    CHECK(model.PickerSelectedValue() == SettingsMenuModel::kLanguageCustom);
    model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(model.page() == SettingsMenuModel::Page::Editor);
    CHECK(model.editor_key() == "whisper_language");
    model.SetEditorText("fr");
    const auto err = model.CommitEditor();
    CHECK_FALSE(err.has_value());
    CHECK(store.GetString("whisper_language") == "fr");
    CHECK(model.dirty());

    // Cloud provider: OpenLanguagePicker targets stt_language and queries provider.
    store.SetString("stt_provider", "elevenlabs");
    model.Apply(SettingsMenuModel::Action::OpenLanguagePicker);
    CHECK(model.page() == SettingsMenuModel::Page::Picker);
    CHECK(model.picker_kind() == SettingsMenuModel::PickerKind::Language);
    CHECK(model.picker_key() == "stt_language");
    CHECK(last_provider == "elevenlabs");
    CHECK(fetch_calls == 2);
    // Refresh re-queries the provider API.
    model.RefreshLanguagePicker();
    CHECK(fetch_calls == 3);

    // Pick "hi" (index 2: auto=0, en=1, hi=2).
    while (model.picker_cursor() > 0) {
        model.Apply(SettingsMenuModel::Action::Up);
    }
    model.Apply(SettingsMenuModel::Action::Down);
    model.Apply(SettingsMenuModel::Action::Down);
    CHECK(model.PickerSelectedValue() == "hi");
    model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(model.page() == SettingsMenuModel::Page::Items);
    CHECK(store.GetString("stt_language") == "hi");
}

TEST_CASE("TUI daemon sleep and quit actions") {
    SettingsStore store("");
    SettingsMenuModel model(store);

    CHECK(model.Apply(SettingsMenuModel::Action::SleepDaemon).find("not available") !=
          std::string::npos);
    CHECK(model.Apply(SettingsMenuModel::Action::QuitDaemon).find("not available") !=
          std::string::npos);

    int sleep_calls = 0;
    int quit_calls = 0;
    model.SetSleepDaemonFn([&]() -> std::pair<bool, std::string> {
        ++sleep_calls;
        return {true, "daemon sleeping (models unloaded)"};
    });
    model.SetQuitDaemonFn([&]() -> std::pair<bool, std::string> {
        ++quit_calls;
        return {true, "daemon shut down completely"};
    });

    CHECK(model.Apply(SettingsMenuModel::Action::SleepDaemon) ==
          "daemon sleeping (models unloaded)");
    CHECK(sleep_calls == 1);

    // TUI-03: QuitDaemon requires a second confirmation press.
    const std::string arm_msg = model.Apply(SettingsMenuModel::Action::QuitDaemon);
    CHECK(arm_msg.find("confirm") != std::string::npos);
    CHECK(quit_calls == 0);
    // Any other action disarms the pending confirmation.
    model.Apply(SettingsMenuModel::Action::Down);
    const std::string rearm_msg = model.Apply(SettingsMenuModel::Action::QuitDaemon);
    CHECK(rearm_msg.find("confirm") != std::string::npos);
    CHECK(quit_calls == 0);
    // Second consecutive press executes shutdown.
    CHECK(model.Apply(SettingsMenuModel::Action::QuitDaemon) == "daemon shut down completely");
    CHECK(quit_calls == 1);
}

TEST_CASE("TUI-06: UTF-8 cursor movement, mid-string insert, delete, word-delete, clear, and kill") {
    const std::string path = TempConfigPath("cursor_edit");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);
    model.SetEditorText("ab\xC3\xA9" "cd ef");  // "abécd ef"

    CHECK(model.editor_cursor() == model.editor_draft().size());
    REQUIRE(model.EditorMoveLeft());   // before 'f'
    REQUIRE(model.EditorMoveLeft());   // before 'e'
    REQUIRE(model.EditorMoveLeft());   // before ' '
    REQUIRE(model.EditorMoveLeft());   // before 'd'
    REQUIRE(model.EditorMoveLeft());   // before 'c'
    REQUIRE(model.EditorMoveLeft());   // before 'é' (skips both UTF-8 bytes)
    CHECK(model.editor_cursor() == 2);

    // Insert mid-string before 'é'.
    model.EditorInsertByte('X');
    CHECK(model.editor_draft() == "abX\xC3\xA9" "cd ef");
    CHECK(model.editor_cursor() == 3);

    // Forward delete removes the entire 2-byte 'é'.
    REQUIRE(model.EditorDeleteChar());
    CHECK(model.editor_draft() == "abXcd ef");
    CHECK(model.editor_cursor() == 3);

    // Move right and kill to end.
    REQUIRE(model.EditorMoveRight());  // after 'c'
    REQUIRE(model.EditorKillToEnd());
    CHECK(model.editor_draft() == "abXc");

    // Append words and test Ctrl+W (delete word) and Home/End/Ctrl+U.
    model.SetEditorText("hello world  ");
    REQUIRE(model.EditorDeleteWord());
    CHECK(model.editor_draft() == "hello ");
    model.EditorMoveHome();
    CHECK(model.editor_cursor() == 0);
    CHECK_FALSE(model.EditorMoveLeft());
    model.EditorMoveEnd();
    CHECK(model.editor_cursor() == model.editor_draft().size());
    CHECK_FALSE(model.EditorMoveRight());
    REQUIRE(model.EditorClearLine());
    CHECK(model.editor_draft().empty());
    CHECK(model.editor_cursor() == 0);
    std::remove(path.c_str());
}

TEST_CASE("TUI-07: picker live search filter and is_current badge") {
    const std::string path = TempConfigPath("picker_filter");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("mic_device", "USB Desk Mic");

    auto model = FocusRow(store, "mic_device");
    REQUIRE(model != nullptr);
    model->SetCaptureDevices({"Built-in Array", "USB Desk Mic", "Bluetooth Headset"});
    model->Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model->page() == SettingsMenuModel::Page::Picker);
    REQUIRE(model->picker_rows().size() == 4);
    CHECK_FALSE(model->picker_rows()[0].is_current);
    CHECK_FALSE(model->picker_rows()[1].is_current);
    CHECK(model->picker_rows()[2].is_current);
    CHECK_FALSE(model->picker_rows()[3].is_current);
    CHECK(model->picker_visible_indices().size() == 4);

    // Case-insensitive substring filter narrows visible rows and snaps cursor.
    model->SetPickerFilter("blue");
    REQUIRE(model->picker_visible_indices().size() == 1);
    CHECK(model->picker_visible_indices()[0] == 3);
    CHECK(model->picker_cursor() == 3);
    CHECK(model->PickerSelectedValue() == "Bluetooth Headset");

    // Backspace widens filter back; Clear restores all rows.
    REQUIRE(model->PickerFilterBackspace());
    model->ClearPickerFilter();
    CHECK(model->picker_visible_indices().size() == 4);
    std::remove(path.c_str());
}

TEST_CASE("TUI-08: dirty tracking, DirtyKeysSummary, NeedsRestartForDirtyKeys, and ComposeItemRow gutter") {
    const std::string path = TempConfigPath("dirty_summary");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    CHECK(model.dirty_count() == 0);
    CHECK(model.DirtyKeysSummary().empty());
    CHECK_FALSE(model.NeedsRestartForDirtyKeys());

    // Edit a hot-apply key (hotkey_ptt).
    model.Apply(SettingsMenuModel::Action::Enter);
    model.Apply(SettingsMenuModel::Action::Enter);
    REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
    model.SetEditorText("ctrl+shift+k");
    REQUIRE_FALSE(model.CommitEditor().has_value());
    CHECK(model.dirty_count() == 1);
    CHECK(model.IsKeyDirty("hotkey_ptt"));
    CHECK(model.DirtyKeysSummary().find("hotkey_ptt") != std::string::npos);
    CHECK_FALSE(model.NeedsRestartForDirtyKeys());

    // Verify dirty gutter '*' appears in ComposeItemRow.
    const auto& rows = model.item_rows();
    REQUIRE_FALSE(rows.empty());
    CHECK(rows[0].is_dirty);
    const std::string composed80 = SettingsMenuModel::ComposeItemRow(rows[0], true, 80);
    const std::string composed110 = SettingsMenuModel::ComposeItemRow(rows[0], false, 110);
    CHECK(composed80.rfind(">*", 0) == 0);
    CHECK(composed110.rfind(" *", 0) == 0);
    CHECK(DisplayCols(composed80) <= static_cast<std::size_t>(80 - SettingsMenuModel::kItemPaneX));
    CHECK(DisplayCols(composed110) <= static_cast<std::size_t>(110 - SettingsMenuModel::kItemPaneX));
    CHECK_FALSE(model.CurrentItemHint().empty());

    // Edit a restart-only key (min_hold_ms) -> NeedsRestartForDirtyKeys flips true.
    auto model2 = FocusRow(store, "min_hold_ms");
    REQUIRE(model2 != nullptr);
    model2->Apply(SettingsMenuModel::Action::Enter);
    model2->SetEditorText("450");
    REQUIRE_FALSE(model2->CommitEditor().has_value());
    CHECK(model2->NeedsRestartForDirtyKeys());
    std::remove(path.c_str());
}
