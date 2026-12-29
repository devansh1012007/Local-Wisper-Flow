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
        model.SetLearnCommandSender([this](const std::string& key) {
            sent_key = key;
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
    std::string sent_key;  // the chord key the last learn command named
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

    // Issue #85: two action rows (Capture Hotkey, Test Chord) under each of
    // the five chord settings, and none anywhere else in the whole menu.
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
    CHECK(action_rows == 10);
    std::remove(path.c_str());
}

TEST_CASE("an action row draws no apply-mode marker and fits the width (#81)") {
    SettingsMenuModel::ItemRow row;
    row.label = "Capture Hotkey";
    row.value = "set to Ctrl+F13";
    row.is_action = true;
    for (const int width : {80, 120}) {
        const std::string line = SettingsMenuModel::ComposeItemRow(row, true, width);
        CHECK(DisplayCols(line) <= static_cast<std::size_t>(width));
        CHECK(line.find("[applies now]") == std::string::npos);
        CHECK(line.find("[restart]") == std::string::npos);
        CHECK(line.find("Capture Hotkey") != std::string::npos);
        CHECK(line.find("set to Ctrl+F13") != std::string::npos);
    }
    // A config row on the same width still carries its marker.
    SettingsMenuModel::ItemRow config_row;
    config_row.key = "hotkey_ptt";
    config_row.label = "Hotkey Ptt";
    config_row.value = "Ctrl+F13";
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
    const std::string path = SeedChord("capturessame", "Ctrl+F13");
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

    h.DaemonWrites(h.now_ms, LearnOutcome::Captured, "Ctrl+F13");
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == LS::Learned);
    CHECK(h.model.learn_detail() == "Ctrl+F13");
    CHECK(h.model.LearnStatusLine() == "Hotkey set to Ctrl+F13");
    CHECK(h.model.item_rows()[1].value == "set to Ctrl+F13");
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
    // Issue #85: the budget is a live countdown from the listener's
    // constant instead of a fixed "10 s timeout" suffix.
    const std::string hint = h.model.LearnStatusLine();
    CHECK(hint ==
          "Press the new hotkey (" + rendered(kLearnModeTimeoutMs) +
              " left); Esc cancels; a modifier held " + rendered(kModifierOnlyHoldMs) + " binds");
    // The hint fits an 80-column terminal uncut: the status line is drawn
    // into width - 1 columns and the old 110-column text lost its end.
    CHECK(hint.size() <= 79);  // the width - 1 budget of an 80-column terminal
    CHECK(SettingsMenuModel::FitEllipsis(hint, 79) == hint);
    CHECK(hint.find("Esc cancels") != std::string::npos);
    CHECK(hint.find("Esc cancels") != std::string::npos);
    CHECK(hint.find("left") != std::string::npos);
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

// --- Issue #85: press-to-capture for every chord, the countdown, the test ---

namespace {

// Walks to the Hotkeys group and returns its rows.
std::vector<SettingsMenuModel::ItemRow> HotkeyRows(SettingsStore& store) {
    SettingsMenuModel walker(store);
    walker.Apply(SettingsMenuModel::Action::Enter);
    return walker.item_rows();
}

}  // namespace

TEST_CASE("every chord setting offers a capture row and a test row right under it (#85)") {
    const std::string path = TempConfigPath("chordrows");
    std::remove(path.c_str());
    SettingsStore store(path);
    const auto rows = HotkeyRows(store);
    using RowAction = SettingsMenuModel::ItemRow::RowAction;
    for (const char* key : lwf::linuxplatform::hotkey::kChordKeys) {
        CAPTURE(key);
        std::size_t index = rows.size();
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].key == key) {
                index = i;
            }
        }
        REQUIRE(index < rows.size());
        REQUIRE(index + 2 < rows.size());
        CHECK(rows[index + 1].is_action);
        CHECK(rows[index + 1].key.empty());
        CHECK(rows[index + 1].label == "Capture Hotkey");
        CHECK(rows[index + 1].action == RowAction::Capture);
        CHECK(rows[index + 1].action_key == key);
        CHECK(rows[index + 1].value == "press Enter, then the new chord");
        CHECK(rows[index + 2].is_action);
        CHECK(rows[index + 2].key.empty());
        CHECK(rows[index + 2].label == "Test Chord");
        CHECK(rows[index + 2].action == RowAction::Test);
        CHECK(rows[index + 2].action_key == key);
        CHECK(rows[index + 2].value == "press Enter, then the chord");
    }
    // The single-key ints get no action rows.
    for (const auto& row : rows) {
        if (row.is_action) {
            CHECK(lwf::linuxplatform::hotkey::IsChordKey(row.action_key));
        }
    }
    std::remove(path.c_str());
}

TEST_CASE("a capture names its chord key to the daemon and reports the chord saved under it (#85)") {
    const std::string path = TempConfigPath("capturecancel");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store, path);

    h.model.BeginHotkeyCapture("hotkey_cancel");
    REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Waiting);
    CHECK(h.sent_key == "hotkey_cancel");
    CHECK(h.model.learn_key() == "hotkey_cancel");
    // The daemon saved the chord under the captured key, not hotkey_ptt.
    {
        SettingsStore outside(path);
        outside.Load();
        outside.SetString("hotkey_cancel", "Ctrl+F13");
        REQUIRE(outside.Save());
    }
    h.DaemonWrites(h.now_ms, lwf::linuxplatform::LearnOutcome::Captured, "Ctrl+F13");
    store.Load();
    h.model.PollHotkeyCapture();
    CHECK(h.model.learn_state() == SettingsMenuModel::LearnState::Learned);
    CHECK(h.model.learn_detail() == "Ctrl+F13");
    CHECK(store.GetString("hotkey_cancel") == "Ctrl+F13");
    CHECK(store.GetString("hotkey_ptt").empty());
    CHECK(h.model.LearnStatusLine() == "Hotkey set to Ctrl+F13");

    // The same through the row: Enter on the cancel key's Capture row sends
    // that key.
    h.FocusKey("hotkey_cancel");
    for (int move = 0; move < 4; ++move) {  // onto its Capture Hotkey row
        const auto& row = h.model.item_rows()[static_cast<std::size_t>(h.model.item_cursor())];
        if (row.action == SettingsMenuModel::ItemRow::RowAction::Capture &&
            row.action_key == "hotkey_cancel") {
            break;
        }
        h.model.Apply(SettingsMenuModel::Action::Down);
    }
    REQUIRE(h.model.item_rows()[static_cast<std::size_t>(h.model.item_cursor())].action_key ==
            "hotkey_cancel");
    h.model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(h.model.learn_state() == SettingsMenuModel::LearnState::Waiting);
    CHECK(h.sent_key == "hotkey_cancel");
    std::remove(path.c_str());
}

TEST_CASE("a captured chord that shadows another binding waits for keep or cancel (#85)") {
    const std::string path = TempConfigPath("captureconflict");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("hotkey_cancel", "Ctrl+F13");
    store.SetString("hotkey_ptt", "F13");
    REQUIRE(store.Save());
    store.Load();
    CaptureHarness h(store, path);

    SUBCASE("Enter keeps the chord through the store, like a typed edit") {
        h.model.BeginHotkeyCapture("hotkey_ptt");
        REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Waiting);
        // The daemon captured Ctrl+K, found it shadows the cancel chord and
        // saved nothing.
        h.DaemonWrites(h.now_ms, lwf::linuxplatform::LearnOutcome::Conflict, "Ctrl+F13");
        store.Load();
        h.model.PollHotkeyCapture();
        REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Conflict);
        CHECK(h.model.learn_detail() == "Ctrl+F13");
        REQUIRE(h.model.learn_conflicts().size() == 1);
        CHECK(h.model.learn_conflicts()[0].key == "hotkey_cancel");
        CHECK(h.model.LearnStatusLine() ==
              "Ctrl+F13 shadows cancel hotkey (Ctrl+F13) - Enter keeps it, Esc cancels");
        CHECK_FALSE(h.model.dirty());
        CHECK(store.GetString("hotkey_ptt") == "F13");  // nothing saved yet

        h.model.Apply(SettingsMenuModel::Action::Enter);
        CHECK(h.model.learn_state() == SettingsMenuModel::LearnState::Learned);
        CHECK(h.model.dirty());
        CHECK(store.GetString("hotkey_ptt") == "Ctrl+F13");
        // The keep is a hot-apply edit: the normal save reports it live.
        CHECK(h.model.ChangedRestartOnlyKeys().empty());
        CHECK(h.model.status() == "push-to-talk hotkey set to Ctrl+F13 - F2 saves and applies it");
    }
    SUBCASE("Esc cancels and the previous chord stays") {
        h.model.BeginHotkeyCapture("hotkey_ptt");
        h.DaemonWrites(h.now_ms, lwf::linuxplatform::LearnOutcome::Conflict, "Ctrl+F13");
        store.Load();
        h.model.PollHotkeyCapture();
        REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Conflict);
        h.model.Apply(SettingsMenuModel::Action::Back);
        CHECK(h.model.learn_state() == SettingsMenuModel::LearnState::Failed);
        CHECK(h.model.learn_detail() == "cancelled - the previous chord stays");
        CHECK_FALSE(h.model.dirty());
        CHECK(store.GetString("hotkey_ptt") == "F13");
    }
    SUBCASE("any other action lets the chord go") {
        h.model.BeginHotkeyCapture("hotkey_ptt");
        h.DaemonWrites(h.now_ms, lwf::linuxplatform::LearnOutcome::Conflict, "Ctrl+F13");
        store.Load();
        h.model.PollHotkeyCapture();
        REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Conflict);
        h.model.Apply(SettingsMenuModel::Action::Down);
        CHECK(h.model.learn_state() == SettingsMenuModel::LearnState::Failed);
        CHECK_FALSE(h.model.dirty());
    }
    std::remove(path.c_str());
}

TEST_CASE("the waiting line counts down the daemon's learn budget from the send (#85)") {
    const std::string path = TempConfigPath("capturecountdown");
    std::remove(path.c_str());
    SettingsStore store(path);
    CaptureHarness h(store, path);
    h.EnterOnCaptureRow();
    REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Waiting);
    const std::string tail = " s left); Esc cancels; a modifier held 600 ms binds";
    CHECK(h.model.LearnStatusLine() == "Press the new hotkey (10" + tail);
    h.now_ms += 3'500;
    CHECK(h.model.LearnStatusLine() == "Press the new hotkey (7" + tail);
    h.now_ms += 6'400;  // 9.9 s since the send
    CHECK(h.model.LearnStatusLine() == "Press the new hotkey (1" + tail);
    h.now_ms += 200;
    CHECK(h.model.LearnStatusLine() == "Press the new hotkey (0" + tail);
    CHECK(h.model.LearnStatusLine().size() <= 79);
    // The capture row itself shows the wait.
    CHECK(h.model.item_rows()[1].value == "press the new hotkey now...");
    std::remove(path.c_str());
}

// Issue #85: the Test Chord row against a scripted daemon reply.
namespace {

class TestHarness {
public:
    explicit TestHarness(SettingsStore& store) : model(store) {
        model.SetTestCommandSender([this](const std::string& key) {
            ++send_calls;
            sent_key = key;
            return reply;
        });
        model.SetClock([this] { return now_ms; });
    }
    SettingsMenuModel model;
    int send_calls = 0;
    std::string sent_key;
    std::string reply;
    std::int64_t now_ms = 5'000;
};

}  // namespace

TEST_CASE("test chord: the grab state first, then fired or not seen (#85)") {
    using TestState = SettingsMenuModel::TestState;
    const std::string path = TempConfigPath("testchord");
    std::remove(path.c_str());
    SettingsStore store(path);
    TestHarness h(store);

    SUBCASE("grabbed and ready, then the chord fires") {
        h.reply = "ok: testing grabbed";
        h.model.BeginChordTest("hotkey_ptt");
        CHECK(h.sent_key == "hotkey_ptt");
        CHECK(h.send_calls == 1);
        CHECK(h.model.test_state() == TestState::Testing);
        CHECK(h.model.test_detail() == "grabbed and ready");
        CHECK(h.model.TestStatusLine() ==
              "Press the push-to-talk hotkey now - grabbed and ready (5 s left; Esc cancels, or fires the test when Esc is the chord being tested)");
        h.now_ms += 2'000;
        CHECK(h.model.TestStatusLine().find("(3 s left") != std::string::npos);
        h.reply = "ok: waiting 3";
        h.model.PollChordTest();
        CHECK(h.model.test_state() == TestState::Testing);
        CHECK(h.model.test_detail() == "grabbed and ready");  // the grab state stays
        h.reply = "ok: fired";
        h.model.PollChordTest();
        CHECK(h.model.test_state() == TestState::Fired);
        CHECK(h.model.TestStatusLine() == "The chord fired");
        // The result stays until the next action, which clears it.
        h.model.Apply(SettingsMenuModel::Action::Down);
        CHECK(h.model.test_state() == TestState::Idle);
        CHECK(h.model.TestStatusLine().empty());
    }
    SUBCASE("a conflict with another app is named by key") {
        h.reply = "ok: testing conflict Super_L+Super_R";
        h.model.BeginChordTest("hotkey_handsfree");
        CHECK(h.model.test_state() == TestState::Testing);
        CHECK(h.model.test_detail() == "conflicts with another app on Super_L+Super_R");
        h.reply = "ok: notseen";
        h.model.PollChordTest();
        CHECK(h.model.test_state() == TestState::NotSeen);
        CHECK(h.model.TestStatusLine() == "The chord was not seen - press it within seconds of "
                                          "Enter, or try again");
    }
    SUBCASE("not grabbed is reported, and the test still listens") {
        // The cancel chord's idle state is role-aware (D-6: grabbed only
        // while dictating); the generic reason is pinned for hotkey_ptt in
        // the cancel-chord case below.
        h.reply = "ok: testing notgrabbed";
        h.model.BeginChordTest("hotkey_cancel");
        CHECK(h.model.test_detail() == "grabbed only while dictating - press it anyway");
        h.model.CancelChordTest();
        CHECK(h.model.test_state() == TestState::Idle);
    }
    SUBCASE("a daemon that stops answering fails the test at the window") {
        h.reply = "ok: testing grabbed";
        h.model.BeginChordTest("hotkey_ptt");
        h.now_ms += 6'500;
        h.reply = "";
        h.model.PollChordTest();
        CHECK(h.model.test_state() == TestState::Failed);
        CHECK(h.model.test_detail() == "the daemon stopped answering during the test");
        CHECK(h.model.TestStatusLine() == "Chord test failed: the daemon stopped answering during "
                                          "the test");
    }
    std::remove(path.c_str());
}

TEST_CASE("test chord: a reply outside the vocabulary fails at once with the reason (#85)") {
    using TestState = SettingsMenuModel::TestState;
    const std::string path = TempConfigPath("testchordrefused");
    std::remove(path.c_str());
    SettingsStore store(path);
    TestHarness h(store);
    struct Case {
        const char* reply;
        const char* reason;
    };
    const Case cases[] = {
        {"ok: test-hotkey queued", "ok: test-hotkey queued"},  // unknown reply: shown verbatim
        {"err: unknown command", "the running daemon is too old for chord testing (test-hotkey) - "
                                 "restart it after upgrading"},
        {"err: unknown key", "that setting is not a chord"},
        {"err: no hotkey backend", "the daemon has no X11 hotkey backend (evdev session or Wayland)"},
        {"err: no binding", "that setting has no chord to test (its value is empty - unbound)"},
        {"daemon not reachable (/run/x.sock): ENOENT - is the daemon running?",
         "daemon not reachable (/run/x.sock): ENOENT - is the daemon running?"},
        {"", "no reply from the daemon"},
    };
    for (const Case& item : cases) {
        INFO(item.reply);
        h.reply = item.reply;
        const int calls_before = h.send_calls;
        h.model.BeginChordTest("hotkey_command");
        CHECK(h.model.test_state() == TestState::Failed);
        CHECK(h.model.test_detail() == item.reason);
        CHECK(h.model.TestStatusLine() == std::string("Chord test failed: ") + item.reason);
        CHECK(h.send_calls == calls_before + 1);  // no polling of a refused test
        h.model.Apply(SettingsMenuModel::Action::Down);
        CHECK(h.model.test_state() == TestState::Idle);
    }
    // Without a sender the test is refused too.
    SettingsMenuModel unwired(store);
    unwired.BeginChordTest("hotkey_ptt");
    CHECK(unwired.test_state() == TestState::Failed);
    CHECK(unwired.test_detail() == "chord test is not wired in this build");
    std::remove(path.c_str());
}

TEST_CASE("test chord: Enter on the row tests the chord under it, Esc ends the wait, other keys "
          "are swallowed (#85)") {
    using TestState = SettingsMenuModel::TestState;
    const std::string path = TempConfigPath("testchordrow");
    std::remove(path.c_str());
    SettingsStore store(path);
    TestHarness h(store);
    h.reply = "ok: testing grabbed";
    // Walk onto the paste-last key's Test Chord row.
    h.model.Apply(SettingsMenuModel::Action::Enter);  // Hotkeys
    for (std::size_t i = 0; i < h.model.item_rows().size(); ++i) {
        if (h.model.item_rows()[i].label == "Test Chord" &&
            h.model.item_rows()[i].action_key == "hotkey_paste_last") {
            for (std::size_t move = 0; move < i; ++move) {
                h.model.Apply(SettingsMenuModel::Action::Down);
            }
            break;
        }
    }
    REQUIRE(h.model.item_rows()[static_cast<std::size_t>(h.model.item_cursor())].action_key ==
            "hotkey_paste_last");
    h.model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(h.sent_key == "hotkey_paste_last");
    REQUIRE(h.model.test_state() == TestState::Testing);
    CHECK(h.model.TestStatusLine() ==
          "Press the paste-last hotkey now - grabbed and ready (5 s left; Esc cancels, or fires the test when Esc is the chord being tested)");
    // Swallowed while testing: the cursor does not move, no edit opens, and
    // the row shows the wait.
    const int cursor = h.model.item_cursor();
    h.model.Apply(SettingsMenuModel::Action::Down);
    h.model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(h.model.item_cursor() == cursor);
    CHECK(h.model.page() == SettingsMenuModel::Page::Items);
    CHECK(h.model.test_state() == TestState::Testing);
    CHECK(h.model.item_rows()[static_cast<std::size_t>(cursor)].value ==
          "press the chord (grabbed and ready)");
    h.model.Apply(SettingsMenuModel::Action::Back);
    CHECK(h.model.test_state() == TestState::Idle);
    CHECK(h.model.item_cursor() == cursor);  // Esc ended the wait, it did not leave the group
    std::remove(path.c_str());
}

// Review round 1, major 5: a captured Ctrl+K is stored as "Ctrl+0x4b" (the
// binding parser's spelling) and the TUI used to show exactly that. The rows
// and the status line now render the chord by its key names; the store, the
// editor draft and the daemon's file keep the stored text.
TEST_CASE("a captured chord is shown by its key names while the store keeps the stored form (#85)") {
    const std::string path = TempConfigPath("displaychord");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("hotkey_ptt", "F13");
    REQUIRE(store.Save());
    store.Load();
    CaptureHarness h(store, path);

    h.model.BeginHotkeyCapture("hotkey_ptt");
    REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Waiting);
    {
        // The daemon parsed the captured chord and saved its serialized form.
        SettingsStore outside(path);
        outside.Load();
        outside.SetString("hotkey_ptt", "Ctrl+0x4b");
        REQUIRE(outside.Save());
    }
    h.DaemonWrites(h.now_ms, lwf::linuxplatform::LearnOutcome::Captured, "Ctrl+0x4b");
    store.Load();
    h.model.PollHotkeyCapture();
    REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Learned);
    // The model keeps the stored label (it is what a keep would write).
    CHECK(h.model.learn_detail() == "Ctrl+0x4b");
    CHECK(store.GetString("hotkey_ptt") == "Ctrl+0x4b");
    // ... and shows it as the keys the user pressed.
    CHECK(h.model.LearnStatusLine() == "Hotkey set to Ctrl+K");
    // The model sits on the Hotkeys group's rows: read them before any
    // navigation (an action clears the result state).
    int chord_row = -1;
    int capture_row = -1;
    for (std::size_t i = 0; i < h.model.item_rows().size(); ++i) {
        const auto& row = h.model.item_rows()[i];
        if (row.key == "hotkey_ptt") {
            chord_row = static_cast<int>(i);
        }
        if (row.action == SettingsMenuModel::ItemRow::RowAction::Capture &&
            row.action_key == "hotkey_ptt") {
            capture_row = static_cast<int>(i);
        }
    }
    REQUIRE(chord_row >= 0);
    REQUIRE(capture_row == chord_row + 1);
    CHECK(h.model.item_rows()[static_cast<std::size_t>(capture_row)].value == "set to Ctrl+K");
    const auto& chord = h.model.item_rows()[static_cast<std::size_t>(chord_row)];
    CHECK(chord.value == "Ctrl+0x4b");           // the editor starts from the stored text
    CHECK(chord.display_value == "Ctrl+K");      // the row shows the key names
    const std::string line = SettingsMenuModel::ComposeItemRow(chord, true, 80);
    CHECK(line.find("Ctrl+K") != std::string::npos);
    CHECK(line.find("0x4b") == std::string::npos);
    // Opening the editor yields the stored text, which the parser reads back.
    h.FocusKey("hotkey_ptt");
    CHECK(h.model.item_rows()[static_cast<std::size_t>(h.model.item_cursor())].value == "Ctrl+0x4b");
    h.model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(h.model.page() == SettingsMenuModel::Page::Editor);
    CHECK(h.model.editor_draft() == "Ctrl+0x4b");
    h.model.Apply(SettingsMenuModel::Action::Back);
    // A row without a display form is unchanged: the cancel chord's default
    // renders as its own name, and an unbound chord still reads "(empty)".
    int cancel_row = -1;
    for (std::size_t i = 0; i < h.model.item_rows().size(); ++i) {
        if (h.model.item_rows()[i].key == "hotkey_cancel") {
            cancel_row = static_cast<int>(i);
        }
    }
    REQUIRE(cancel_row >= 0);
    CHECK(h.model.item_rows()[static_cast<std::size_t>(cancel_row)].display_value == "Escape");
    std::remove(path.c_str());
}

TEST_CASE("a conflicting chord is named by its key names and kept in its stored form (#85)") {
    const std::string path = TempConfigPath("displayconflict");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("hotkey_cancel", "Ctrl+0x4b");
    store.SetString("hotkey_ptt", "F13");
    REQUIRE(store.Save());
    store.Load();
    CaptureHarness h(store, path);

    h.model.BeginHotkeyCapture("hotkey_ptt");
    h.DaemonWrites(h.now_ms, lwf::linuxplatform::LearnOutcome::Conflict, "Ctrl+0x4b");
    store.Load();
    h.model.PollHotkeyCapture();
    REQUIRE(h.model.learn_state() == SettingsMenuModel::LearnState::Conflict);
    CHECK(h.model.learn_detail() == "Ctrl+0x4b");
    CHECK(h.model.LearnStatusLine() ==
          "Ctrl+K shadows cancel hotkey (Ctrl+K) - Enter keeps it, Esc cancels");
    h.model.Apply(SettingsMenuModel::Action::Enter);
    CHECK(h.model.learn_state() == SettingsMenuModel::LearnState::Learned);
    // The keep writes the stored form, and the status line shows the keys.
    CHECK(store.GetString("hotkey_ptt") == "Ctrl+0x4b");
    CHECK(h.model.status() == "push-to-talk hotkey set to Ctrl+K - F2 saves and applies it");
    std::remove(path.c_str());
}

// Review round 1, minor: the cancel chord's first test reply is always
// "not grabbed" (D-6 keeps it out of the plan while idle), and the row used
// to blame another application or the keyboard layout. The text is
// role-aware now; every other chord keeps the generic reason.
TEST_CASE("test chord: the cancel chord's not-grabbed state says it is grabbed only while dictating (#85)") {
    const std::string path = TempConfigPath("cancelnabbed");
    std::remove(path.c_str());
    SettingsStore store(path);
    TestHarness h(store);
    h.reply = "ok: testing notgrabbed";
    h.model.BeginChordTest("hotkey_cancel");
    REQUIRE(h.model.test_state() == SettingsMenuModel::TestState::Testing);
    CHECK(h.model.test_detail() == "grabbed only while dictating - press it anyway");
    CHECK(h.model.TestStatusLine() == "Press the cancel hotkey now - grabbed only while dictating - "
                                      "press it anyway (5 s left; Esc cancels, or fires the test when Esc is the chord being tested)");
    h.model.Apply(SettingsMenuModel::Action::Down);
    h.model.BeginChordTest("hotkey_ptt");
    CHECK(h.model.test_detail() == "not grabbed (another app may own it, or the layout lacks the "
                                   "key)");
    // The other grab states are the same for every chord.
    h.model.Apply(SettingsMenuModel::Action::Down);
    h.reply = "ok: testing grabbed";
    h.model.BeginChordTest("hotkey_cancel");
    CHECK(h.model.test_detail() == "grabbed and ready");
    std::remove(path.c_str());
}

// Review round 1, required test 8: Enter on Test Chord while the daemon
// still runs a test of the same chord (the user pressed Esc, then Enter
// again within the window) adopts that test instead of failing.
TEST_CASE("test chord: a first reply of waiting adopts the running test (#85)") {
    using TestState = SettingsMenuModel::TestState;
    const std::string path = TempConfigPath("testadopt");
    std::remove(path.c_str());
    SettingsStore store(path);
    TestHarness h(store);
    h.reply = "ok: waiting 3";
    h.model.BeginChordTest("hotkey_handsfree");
    CHECK(h.sent_key == "hotkey_handsfree");
    CHECK(h.model.test_state() == TestState::Testing);
    CHECK(h.model.test_detail() == "press the chord");
    CHECK(h.model.TestStatusLine() ==
          "Press the hands-free hotkey now - press the chord (3 s left; Esc cancels, or fires the test when Esc is the chord being tested)");
    // The window is the daemon's, not a fresh 5 s.
    h.now_ms += 2'500;
    h.reply = "ok: waiting 1";
    h.model.PollChordTest();
    CHECK(h.model.test_state() == TestState::Testing);
    CHECK(h.model.TestStatusLine().find("(1 s left") != std::string::npos);
    h.reply = "ok: fired";
    h.model.PollChordTest();
    CHECK(h.model.test_state() == TestState::Fired);
    std::remove(path.c_str());
}
