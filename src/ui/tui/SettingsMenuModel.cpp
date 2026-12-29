#include "ui/tui/SettingsMenuModel.h"

#include "os/LinuxKeysym.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace {

// P2-9 (FR-16), superseded by kink 3 (2026-12-19): the TUI used to mirror the
// daemon's live-reload key set in a hand-maintained kLinuxLiveKeys list - two
// sources of truth that could drift. The schema's hot_apply flag now IS the
// Linux reload truth (SettingsStore.cpp BuildSchema comment), so the TUI
// reads the schema directly.

// Curated grouping of the schema (plan C07: "TUI lists/persists every
// editable config key"). Keys not listed anywhere land in "Advanced", and a
// unit test proves group coverage == full schema coverage minus the
// reserved, not-wired keys filtered out below (R17-3).
const struct {
    const char* group;
    std::vector<const char*> keys;
} kGroupSpecs[] = {
    {"Hotkeys",
     {"hotkey_ptt", "hotkey_keysym", "hotkey_handsfree", "hotkey_cancel", "hotkey_command",
      "hotkey_paste_last", "hotkey_evdev_enabled", "double_tap_handsfree",
      "double_tap_window_ms", "avoid_altgr_conflict"}},
    {"Speech & STT",
     {"whisper_model_path", "whisper_language", "stt_provider", "stt_consent_accepted",
      "stt_cloud_dictionary_off", "stt_language", "stt_timeout_ms", "stt_max_clips",
      "vad_threshold", "streaming_stt", "streaming_min_segment_ms", "streaming_pause_ms",
      "mic_device", "noise_suppression_enabled", "noise_suppression_strength",
      "agc_enabled"}},
    {"Dictation behavior",
     {"dictation_enabled", "min_hold_ms", "max_recording_ms", "hands_free_silence_ms",
      "release_hangover_ms", "preroll_enabled", "preroll_ms",
      "silence_trim_enabled", "silence_trim_pad_ms", "sound_enabled",
      "sound_volume", "inject_delay_ms", "clipboard_restore_delay_ms"}},
    {"Cleanup & commands",
     {"cleanup_enabled", "llm_model_path", "cleanup_min_words", "cleanup_timeout_ms",
      "cleanup_language_policy", "spoken_commands_aggressive", "dictionary_fuzzy",
      "snippet_mode", "command_timeout_ms"}},
    {"History & privacy",
     {"history_enabled", "keep_raw_in_history", "history_max_entries", "history_max_age_days",
      "debug_log_transcripts"}},
    {"Linux daemon",
     {"daemon_toasts"}},
};

// R17-3 (plan D-3, 2026-12-21): use_remote/remote_endpoint are reserved,
// not wired - the remote gRPC client was removed (issue #42) and nothing
// constructs a remote engine in the daemon, so the menu must not offer
// them as editable settings. The schema entries stay in SettingsStore for
// the future wiring.
bool IsReservedUnwiredKey(const std::string& key) {
    return key == "use_remote" || key == "remote_endpoint";
}

// W06-9 (post-fix wave 2026-12-21): Windows-GUI-only keys. reduce_motion /
// mini_x / mini_y drive the Windows mini badge (MainWindow) and first_run is
// the Windows wizard flag; nothing in the Linux daemon, CLI or TUI reads
// them, yet the "Advanced" catch-all listed them with a false [restart]
// label - a promise that a daemon restart applies them, which never happens
// on this platform. Hidden from the Linux menu like the R17-3 keys; the
// SHARED SCHEMA STAYS UNTOUCHED (the Windows GUI keeps its entries, and
// this predicate is the model's own platform annotation). hotkey_code is
// deliberately NOT here: it is the cross-platform legacy fallback when
// hotkey_ptt is empty (HotkeyBinding.cpp), so it stays editable.
bool IsWindowsOnlyKey(const std::string& key) {
    return key == "reduce_motion" || key == "mini_x" || key == "mini_y" ||
           key == "first_run";
}

// The Linux menu never offers either class of key.
bool IsHiddenFromLinuxMenu(const std::string& key) {
    return IsReservedUnwiredKey(key) || IsWindowsOnlyKey(key);
}

std::string HumanizeKey(const std::string& key) {
    std::string label;
    bool upper_next = true;
    for (const char c : key) {
        if (c == '_') {
            label += ' ';
            upper_next = true;
        } else if (upper_next) {
            label += static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
            upper_next = false;
        } else {
            label += c;
        }
    }
    return label;
}

std::string FormatValue(const SettingsStore& store, const SettingsStore::SchemaEntry& entry) {
    char buffer[64];
    switch (entry.type) {
        case SettingsStore::Type::Int:
            return std::to_string(store.GetInt(entry.key));
        case SettingsStore::Type::Double:
            std::snprintf(buffer, sizeof(buffer), "%.3f", store.GetDouble(entry.key));
            return buffer;
        case SettingsStore::Type::Bool:
            return store.GetBool(entry.key) ? "on" : "off";
        case SettingsStore::Type::String:
            return store.GetString(entry.key);
    }
    return std::string();
}

}  // namespace

SettingsMenuModel::SettingsMenuModel(SettingsStore& store) : store_(store) {
    BuildGroups();
    RefreshItemRows();
}

void SettingsMenuModel::BuildGroups() {
    const auto& schema = SettingsStore::Schema();
    std::vector<bool> claimed(schema.size(), false);
    for (const auto& spec : kGroupSpecs) {
        GroupDef def;
        def.name = spec.group;
        for (const char* key : spec.keys) {
            if (IsHiddenFromLinuxMenu(key)) {
                continue;  // reserved/unwired (R17-3) or Windows-only (W06-9)
            }
            for (std::size_t i = 0; i < schema.size(); ++i) {
                // FR-1 (wave 4, 2026-12-21): both sides are const char*
                // literals from different translation units (the schema in
                // SettingsStore.cpp vs kGroupSpecs above), so pointer ==
                // only matches when the linker pools identical literals
                // (.rodata.str1.1 merging in Release); at -O0 nothing
                // matched and every key fell into "Advanced". Content
                // compare so every build groups the menu the same way.
                if (std::strcmp(schema[i].key, key) == 0 && !claimed[i]) {
                    claimed[i] = true;
                    def.keys.push_back(key);
                }
            }
        }
        if (!def.keys.empty()) {
            groups_.push_back(std::move(def));
        }
    }
    GroupDef advanced;
    advanced.name = "Advanced";
    for (std::size_t i = 0; i < schema.size(); ++i) {
        if (!claimed[i] && !IsHiddenFromLinuxMenu(schema[i].key)) {
            advanced.keys.push_back(schema[i].key);
        }
    }
    if (!advanced.keys.empty()) {
        groups_.push_back(std::move(advanced));
    }
    group_names_.clear();
    for (const GroupDef& def : groups_) {
        group_names_.push_back(def.name);
    }
}

void SettingsMenuModel::RefreshItemRows() {
    item_rows_.clear();
    if (group_cursor_ < 0 || group_cursor_ >= static_cast<int>(groups_.size())) {
        return;
    }
    const auto& schema = SettingsStore::Schema();
    for (const std::string& key : groups_[group_cursor_].keys) {
        for (const auto& entry : schema) {
            if (entry.key == key) {
                ItemRow row;
                row.key = entry.key;
                row.label = HumanizeKey(entry.key);
                row.type = entry.type;
                row.hot_apply = entry.hot_apply;
                row.linux_applies_now = LinuxKeyAppliesOnReload(entry.key);
                row.value = FormatValue(store_, entry);
                // Issue #85: a chord setting shows the keys the user pressed
                // (hotkey::DisplayChord) while `value` keeps the stored text
                // the editor starts from.
                if (lwf::linuxplatform::hotkey::IsChordKey(key)) {
                    row.display_value = lwf::linuxplatform::hotkey::DisplayChord(row.value);
                }
                item_rows_.push_back(std::move(row));
                // Issue #81 / #85: the capture and test action rows ride
                // right under the chord they act on - under every chord
                // setting the menu exposes (os/LinuxHotkeyRules.h). They are
                // not schema keys (empty key, is_action), so the
                // group-coverage contract over config keys is untouched.
                if (lwf::linuxplatform::hotkey::IsChordKey(key)) {
                    ItemRow capture;
                    capture.label = "Capture Hotkey";
                    capture.value = CaptureRowValue(key);
                    capture.is_action = true;
                    capture.action = ItemRow::RowAction::Capture;
                    capture.action_key = key;
                    item_rows_.push_back(std::move(capture));
                    ItemRow test;
                    test.label = "Test Chord";
                    test.value = TestRowValue(key);
                    test.is_action = true;
                    test.action = ItemRow::RowAction::Test;
                    test.action_key = key;
                    item_rows_.push_back(std::move(test));
                }
                break;
            }
        }
    }
}

void SettingsMenuModel::EnterGroup(int index) {
    if (index < 0 || index >= static_cast<int>(groups_.size())) {
        return;
    }
    group_cursor_ = index;
    item_cursor_ = 0;
    RefreshItemRows();
    page_ = Page::Items;
}

void SettingsMenuModel::MoveCursor(int delta, int page_delta) {
    if (page_ == Page::Groups) {
        const int count = static_cast<int>(group_names_.size());
        if (page_delta != 0) {
            group_cursor_ = std::clamp(group_cursor_ + page_delta, 0, count - 1);
        } else {
            group_cursor_ = std::clamp(group_cursor_ + delta, 0, count - 1);
        }
    } else if (page_ == Page::Items) {
        const int count = static_cast<int>(item_rows_.size());
        if (page_delta != 0) {
            item_cursor_ = std::clamp(item_cursor_ + page_delta, 0, count - 1);
        } else {
            item_cursor_ = std::clamp(item_cursor_ + delta, 0, count - 1);
        }
    }
}

// --- #48 (mic picker) -------------------------------------------------------

void SettingsMenuModel::SetCaptureDevices(const std::vector<std::string>& devices) {
    // Store verbatim; the picker is (re)built at open time so a refresh while
    // a picker is closed always lands in the next session. A refresh while
    // the picker IS open keeps the current rows (the user is mid-choice on
    // a stable list; device hotplug mid-choice lands on the next open).
    capture_devices_ = devices;
}

void SettingsMenuModel::OpenDevicePicker() {
    picker_rows_.clear();
    PickerRow default_row;
    default_row.label = "System default";
    default_row.value = "";
    picker_rows_.push_back(std::move(default_row));
    for (const std::string& device : capture_devices_) {
        PickerRow row;
        row.label = device;
        row.value = device;
        picker_rows_.push_back(std::move(row));
    }
    // Start the cursor on the row matching the current mic_device: unset or
    // unmatched lands on the system default (row 0), the previous value
    // lands on itself so Enter is a no-op selection.
    const std::string current = store_.GetString("mic_device");
    picker_cursor_ = 0;
    for (std::size_t i = 0; i < picker_rows_.size(); ++i) {
        if (picker_rows_[i].value == current) {
            picker_cursor_ = static_cast<int>(i);
            break;
        }
    }
    page_ = Page::Picker;
    status_ = "pick the microphone - Enter selects, Esc cancels";
}

void SettingsMenuModel::MovePickerCursor(int delta, int page_delta) {
    const int count = static_cast<int>(picker_rows_.size());
    if (count == 0) {
        return;
    }
    if (page_delta != 0) {
        picker_cursor_ = std::clamp(picker_cursor_ + page_delta, 0, count - 1);
    } else {
        picker_cursor_ = std::clamp(picker_cursor_ + delta, 0, count - 1);
    }
}

void SettingsMenuModel::CommitPickerSelection() {
    if (picker_cursor_ < 0 || picker_cursor_ >= static_cast<int>(picker_rows_.size())) {
        page_ = Page::Items;
        return;
    }
    // mic_device is a String schema key - SetString is the same write the
    // free-text editor's CommitEditor performs, so both paths persist
    // identically (and Save + SIGHUP applies it live, #48's daemon wiring).
    const std::string selected = picker_rows_[picker_cursor_].value;
    store_.SetString("mic_device", selected);
    dirty_ = true;
    MarkKeyDirty("mic_device");
    status_ = "mic_device set to " + (selected.empty() ? "(system default)" : selected);
    RefreshItemRows();
    page_ = Page::Items;
}

std::string SettingsMenuModel::PickerSelectedValue() const {
    if (picker_cursor_ < 0 || picker_cursor_ >= static_cast<int>(picker_rows_.size())) {
        return std::string();
    }
    return picker_rows_[picker_cursor_].value;
}

bool SettingsMenuModel::ToggleBool(const ItemRow& row) {
    const bool value = !store_.GetBool(row.key);
    store_.SetBool(row.key, value);
    dirty_ = true;
    MarkKeyDirty(row.key);
    status_ = row.label + ": " + (value ? "on" : "off");
    RefreshItemRows();
    return true;
}

void SettingsMenuModel::BeginEdit() {
    if (item_cursor_ < 0 || item_cursor_ >= static_cast<int>(item_rows_.size())) {
        return;
    }
    const ItemRow& row = item_rows_[item_cursor_];
    if (row.is_action) {
        // Issue #81 / #85: Enter runs the action (capture or test) - there
        // is nothing to edit.
        RunRowAction(row);
        return;
    }
    if (row.type == SettingsStore::Type::Bool) {
        ToggleBool(row);
        return;
    }
    // #48 (mic picker): mic_device edits as a selection list when the
    // frontend supplied capture device names - the exact-name contract
    // ("mic_device must match a device name exactly") stops being a
    // hand-typed guess. No list (light build / no enumeration) keeps the
    // free-text editor with a hint, the honest degrade.
    if (row.key == "mic_device") {
        if (!capture_devices_.empty()) {
            OpenDevicePicker();
            return;
        }
        status_ = "no device list in this build - type the exact device name";
    }
    editor_key_ = row.key;
    editor_draft_ = row.value;
    page_ = Page::Editor;
}

void SettingsMenuModel::SetEditorText(const std::string& text) {
    editor_draft_ = text;
}

void SettingsMenuModel::EditorInsertByte(char byte) {
    editor_draft_ += byte;
}

bool SettingsMenuModel::EditorBackspaceChar() {
    if (editor_draft_.empty()) {
        return false;
    }
    // Remove one UTF-8 character: back up over continuation bytes (10xxxxxx)
    // to the lead byte, then erase from there (audit L1: byte-wise pop_back
    // used to shred multibyte characters).
    std::size_t pos = editor_draft_.size() - 1;
    while (pos > 0 && (static_cast<unsigned char>(editor_draft_[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    editor_draft_.erase(pos);
    return true;
}

std::optional<std::string> SettingsMenuModel::CommitEditor() {
    const auto& schema = SettingsStore::Schema();
    const SettingsStore::SchemaEntry* entry = nullptr;
    for (const auto& candidate : schema) {
        if (candidate.key == editor_key_) {
            entry = &candidate;
            break;
        }
    }
    if (entry == nullptr) {
        page_ = Page::Items;
        return std::string("unknown key");
    }
    try {
        switch (entry->type) {
            case SettingsStore::Type::Int: {
                // W06-3: full-consumption parse. stoll ignores anything
                // after the number, so "60000xyz" used to commit as 60000
                // with a plain "set" status - a mid-edit typo silently
                // became a different value. The pos out-parameter reports
                // how much was consumed; anything short of the whole draft
                // is the same invalid-value error as unparsable text, and
                // the draft stays open.
                std::size_t parsed_len = 0;
                const long long parsed = std::stoll(editor_draft_, &parsed_len);
                if (parsed_len != editor_draft_.size()) {
                    return std::string("invalid value for " + std::string(entry->key));
                }
                const long long min = static_cast<long long>(entry->min_value);
                const long long max = static_cast<long long>(entry->max_value);
                const long long clamped = std::clamp(parsed, min, max);
                store_.SetInt(entry->key, static_cast<int>(clamped));
                if (clamped != parsed) {
                    status_ = "clamped to [" + std::to_string(min) + ", " + std::to_string(max) +
                              "]";
                } else {
                    status_ = std::string(entry->key) + " set";
                }
                break;
            }
            case SettingsStore::Type::Double: {
                // W06-3: same full-consumption rule for doubles ("0.8junk"
                // must not commit as 0.8).
                std::size_t parsed_len = 0;
                const double parsed = std::stod(editor_draft_, &parsed_len);
                if (parsed_len != editor_draft_.size()) {
                    return std::string("invalid value for " + std::string(entry->key));
                }
                // R09-1: stod happily parses "nan"/"inf" and
                // std::clamp(NaN) is NaN - SetNumber's range guard misses
                // it, config.json gets a JSON null, and the next load
                // silently reverts to the default. Non-finite input is an
                // invalid value, same as unparsable text (draft untouched).
                if (!std::isfinite(parsed)) {
                    return std::string("invalid value for " + std::string(entry->key));
                }
                const double clamped = std::clamp(parsed, entry->min_value, entry->max_value);
                store_.SetDouble(entry->key, clamped);
                if (clamped != parsed) {
                    // W06-6: identical reporting to the Int branch - a
                    // silent clamp (5 -> 1.0 for vad_threshold) used to
                    // show a plain "set", hiding that the value changed.
                    char range[64];
                    std::snprintf(range, sizeof(range), "clamped to [%.3f, %.3f]",
                                  entry->min_value, entry->max_value);
                    status_ = range;
                } else {
                    status_ = std::string(entry->key) + " set";
                }
                break;
            }
            case SettingsStore::Type::String:
                store_.SetString(entry->key, editor_draft_);
                status_ = std::string(entry->key) + " set";
                break;
            case SettingsStore::Type::Bool:
                return std::string("bool keys toggle with Enter");
        }
    } catch (const std::exception&) {
        // Invalid text for the type - the caller shows the returned error and
        // the draft stays untouched.
        return std::string("invalid value for " + std::string(entry->key));
    }
    dirty_ = true;
    MarkKeyDirty(entry->key);
    RefreshItemRows();
    page_ = Page::Items;
    return std::nullopt;
}

std::string SettingsMenuModel::Apply(Action action) {
    // Issue #81: while the daemon owns the keyboard for a capture, a key
    // that reaches the TUI was pressed outside the grab - Esc ends the
    // wait (the daemon's own session ends by Escape or its 10 s timeout);
    // everything else is swallowed so the menu does not move under a
    // capture the user cannot see.
    if (learn_state_ == LearnState::Waiting) {
        if (action == Action::Back) {
            CancelHotkeyCapture();
        }
        return LearnStatusLine();
    }
    // Issue #85: an armed chord test waits for the chord the user is about
    // to press - a key that reaches the TUI was pressed outside the grab;
    // Esc ends the TUI's wait and everything else is swallowed.
    if (test_state_ == TestState::Testing) {
        if (action == Action::Back) {
            CancelChordTest();
        }
        return TestStatusLine();
    }
    // Issue #85: a conflicting chord waits for the user's decision - Enter
    // keeps it (through the store, like a typed edit), Esc cancels. Any
    // other action lets it go (the previous chord stays).
    bool result_just_set = false;
    if (learn_state_ == LearnState::Conflict) {
        if (action == Action::Enter) {
            KeepConflictingChord();
            return status_;
        }
        // The cancellation IS this action's result: it stays on the status
        // line like any other result instead of being cleared below.
        CancelConflictingChord();
        result_just_set = true;
        if (action == Action::Back) {
            return LearnStatusLine();
        }
    }
    if (result_just_set) {
        quit_armed_ = false;
        reload_armed_ = false;
        return status_;
    }
    // A capture or test result (Learned/Failed, Fired/NotSeen) stays on the
    // status line until the next action, whatever it is; the action may
    // start a new capture or test.
    if (learn_state_ == LearnState::Learned || learn_state_ == LearnState::Failed) {
        SetLearnState(LearnState::Idle, std::string());
    }
    if (test_state_ == TestState::Fired || test_state_ == TestState::NotSeen ||
        test_state_ == TestState::Failed) {
        SetTestState(TestState::Idle, std::string());
    }
    switch (action) {
        case Action::Up:
            if (page_ == Page::Picker) {
                MovePickerCursor(-1, 0);
            } else {
                MoveCursor(-1, 0);
            }
            break;
        case Action::Down:
            if (page_ == Page::Picker) {
                MovePickerCursor(1, 0);
            } else {
                MoveCursor(1, 0);
            }
            break;
        case Action::PageUp:
            if (page_ == Page::Picker) {
                MovePickerCursor(0, -8);
            } else {
                MoveCursor(0, -8);
            }
            break;
        case Action::PageDown:
            if (page_ == Page::Picker) {
                MovePickerCursor(0, 8);
            } else {
                MoveCursor(0, 8);
            }
            break;
        case Action::Enter:
            if (page_ == Page::Groups) {
                EnterGroup(group_cursor_);
                status_.clear();
            } else if (page_ == Page::Items) {
                BeginEdit();
            } else if (page_ == Page::Picker) {
                CommitPickerSelection();
            }
            break;
        case Action::Back:
            if (page_ == Page::Items) {
                page_ = Page::Groups;
                status_.clear();
            } else if (page_ == Page::Editor) {
                page_ = Page::Items;
                status_ = "edit cancelled";
            } else if (page_ == Page::Picker) {
                page_ = Page::Items;
                status_ = "mic pick cancelled";
            }
            break;
        case Action::Save:
            // The frontend persists (needs the config path + daemon pid) and
            // calls MarkSaved; the model only reports.
            return "save";
        case Action::ReloadFromDisk:
            // W06-5: reloading discards unsaved edits - the same
            // double-press confirmation Quit uses (FR-17 parity). The
            // first ReloadFromDisk arms ("confirm-reload" -> the frontend
            // flashes the prompt); the second goes through and the frontend
            // performs the actual disk reload + model rebuild.
            if (dirty_ && !reload_armed_) {
                reload_armed_ = true;
                quit_armed_ = false;  // one pending confirmation at a time
                return "confirm-reload";
            }
            reload_armed_ = false;  // the confirmation was consumed
            return "reload";
        case Action::Quit:
            // P2-9 (FR-17): quitting with unsaved changes asks first. The
            // first Quit arms the confirmation (any other action disarms
            // it); the second Quit goes through.
            if (dirty_ && !quit_armed_) {
                quit_armed_ = true;
                reload_armed_ = false;  // one pending confirmation at a time
                return "confirm-quit";
            }
            return "quit";
    }
    // Any navigation disarms a pending quit/reload confirmation.
    quit_armed_ = false;
    reload_armed_ = false;
    return status_;
}

std::string SettingsMenuModel::MarkSaved(bool saved, bool daemon_reloaded) {
    // R09-2: any save attempt changes what a pending quit confirmation was
    // armed for (a failed save keeps the changes unsaved, a successful one
    // persists them) - disarm it so a later q asks again instead of quitting
    // blind and discarding changes. The reload confirmation disarms too
    // (W06-5): the model is clean after a successful save anyway.
    quit_armed_ = false;
    reload_armed_ = false;
    if (!saved) {
        // UP-N12: a failed save keeps the unsaved flag and says so.
        status_ = "save failed; changes still unsaved";
        return status_;
    }
    const std::vector<std::string> restart_keys = ChangedRestartOnlyKeys();
    dirty_keys_.clear();
    dirty_ = false;
    if (!daemon_reloaded) {
        status_ = "saved (no daemon running; changes apply at next start)";
        return status_;
    }
    if (restart_keys.empty()) {
        status_ = "saved; daemon reloaded (all changed keys apply now)";
        return status_;
    }
    // FR-16/E-15: name the keys that need the restart instead of the old
    // blanket "daemon reloaded".
    std::string joined;
    for (std::size_t i = 0; i < restart_keys.size() && i < 4; ++i) {
        if (i > 0) {
            joined += ", ";
        }
        joined += restart_keys[i];
    }
    if (restart_keys.size() > 4) {
        joined += " +" + std::to_string(restart_keys.size() - 4) + " more";
    }
    status_ = "saved; live keys reloaded; restart required for: " + joined + " (E-15)";
    return status_;
}

std::vector<std::string> SettingsMenuModel::ChangedRestartOnlyKeys() const {
    std::vector<std::string> keys;
    for (const std::string& key : dirty_keys_) {
        if (!LinuxKeyAppliesOnReload(key)) {
            keys.push_back(key);
        }
    }
    return keys;
}

bool SettingsMenuModel::LinuxKeyAppliesOnReload(const std::string& key) {
    // Single source of truth: the schema's hot_apply flag (kink 3, 2026-12-19).
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        if (key == entry.key) {
            return entry.hot_apply;
        }
    }
    return false;
}

std::string SettingsMenuModel::FitEllipsis(const std::string& text, int columns) {
    if (columns <= 0) {
        return std::string();
    }
    if (static_cast<int>(text.size()) <= columns) {
        return text;  // display width <= byte count: already fits
    }
    if (columns == 1) {
        return "\xE2\x80\xA6";  // "…"
    }
    // Keep the first columns-1 columns and mark the cut with an ellipsis.
    // Back up over UTF-8 continuation bytes so no character is split.
    std::size_t cut = static_cast<std::size_t>(columns) - 1;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    return text.substr(0, cut) + "\xE2\x80\xA6";
}

std::string SettingsMenuModel::FitEllipsisTail(const std::string& text, int columns) {
    if (columns <= 0) {
        return std::string();
    }
    if (static_cast<int>(text.size()) <= columns) {
        return text;
    }
    if (columns == 1) {
        return "\xE2\x80\xA6";
    }
    // Keep the LAST columns-1 columns (the end being typed) and mark the
    // cut with a leading ellipsis. Walk back whole UTF-8 characters while
    // they fit the budget.
    const std::size_t budget = static_cast<std::size_t>(columns) - 1;
    std::size_t start = text.size();
    std::size_t kept = 0;
    while (start > 0) {
        std::size_t lead = start - 1;
        while (lead > 0 && (static_cast<unsigned char>(text[lead]) & 0xC0) == 0x80) {
            --lead;
        }
        const std::size_t char_bytes = start - lead;
        if (kept + char_bytes > budget) {
            break;
        }
        start = lead;
        kept += char_bytes;
    }
    return "\xE2\x80\xA6" + text.substr(start);
}

std::string SettingsMenuModel::ComposeItemRow(const ItemRow& row, bool selected, int width) {
    // W06-2: composed so every row fits the terminal width. The apply-mode
    // marker is the fixed, never-truncated part (the README's headline
    // feature) - the label and value columns flex around it and the value is
    // ellipsized BEFORE the marker, so at the advertised 80-column minimum
    // nothing wraps onto the next row (the old fixed-width format needed
    // 90-91 columns).
    constexpr int kCursorCols = 2;   // "> " or "  "
    constexpr int kLabelCols = 22;   // longest label is 26 chars
    constexpr int kMarkerCols = 13;  // "[applies now]"
    const int value_cols =
        width - kItemPaneX - kCursorCols - kLabelCols - 1 - 1 - kMarkerCols;
    if (value_cols < 1) {
        return std::string();  // below the composed minimum; the TUI's size
                               // gate (kMinCols = 80) already replaced the UI
    }
    std::string label = FitEllipsis(row.label, kLabelCols);
    // Issue #85: a chord row shows its key names (display_value) and keeps
    // the stored text only for the editor; an empty chord still reads
    // "(empty)".
    const std::string& shown = row.display_value.empty() ? row.value : row.display_value;
    std::string value = shown.empty() ? std::string("(empty)") : shown;
    value = FitEllipsis(value, value_cols);
    std::string line;
    line.reserve(static_cast<std::size_t>(kCursorCols + kLabelCols + 1 + value_cols + 1 +
                                          kMarkerCols));
    line += selected ? '>' : ' ';
    line += ' ';
    line += label;
    if (const int pad = kLabelCols - static_cast<int>(label.size()); pad > 0) {
        line.append(static_cast<std::size_t>(pad), ' ');
    }
    line += ' ';
    line += value;
    if (const int pad = value_cols - static_cast<int>(value.size()); pad > 0) {
        line.append(static_cast<std::size_t>(pad), ' ');
    }
    // Issue #81: an action row is not a config key - it has no apply mode,
    // so no marker is drawn for it (the line simply ends earlier).
    if (row.is_action) {
        return line;
    }
    line += ' ';
    // The marker is always fully drawn (never the truncated part) and is
    // not padded - trailing spaces at the right edge would wrap.
    line += row.linux_applies_now ? "[applies now]" : "[restart]";
    return line;
}

void SettingsMenuModel::MarkKeyDirty(const std::string& key) {
    dirty_keys_.insert(key);
    quit_armed_ = false;
    reload_armed_ = false;
}

std::string SettingsMenuModel::KeysymHint() const {
    if (page_ != Page::Items || item_cursor_ < 0 ||
        item_cursor_ >= static_cast<int>(item_rows_.size())) {
        return std::string();
    }
    const ItemRow& row = item_rows_[item_cursor_];
    if (row.type != SettingsStore::Type::Int || row.key != "hotkey_keysym") {
        return std::string();
    }
    const int value = store_.GetInt(row.key);
    if (value <= 0) {
        return "0 = unmapped (uses the chord above)";
    }
    return "0x" + [&] {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "%x", value);
        return std::string(buffer);
    }() + " = " + lwf::linuxkeys::KeysymDisplayName(static_cast<std::uint32_t>(value));
}

// --- Issue #81 / #85: hotkey capture and test (daemon learn mode) ------------

namespace {

// The listener's budget rendered for the status line: whole seconds as
// "10 s", anything else in milliseconds ("600 ms" - exact, no rounding, the
// same figure the daemon logs at session start).
std::string FormatLearnDuration(std::int64_t ms) {
    if (ms % 1000 == 0) {
        return std::to_string(ms / 1000) + " s";
    }
    return std::to_string(ms) + " ms";
}

// Issue #85: whole seconds left in a window that ends at `deadline_ms`
// (0 once it has passed).
int SecondsLeft(std::int64_t now_ms, std::int64_t deadline_ms) {
    const std::int64_t left = deadline_ms - now_ms;
    return left <= 0 ? 0 : static_cast<int>((left + 999) / 1000);
}

// Issue #85: the grab state of an armed test, for the row and the status line.
// The cancel chord is grabbed only while dictating (D-6), so while idle its
// reply is always "not grabbed" - for that chord the text says so instead of
// blaming another application or the keyboard layout (review round 1).
std::string TestingText(const lwf::linuxplatform::hotkey::TestReply& reply,
                        const std::string& key) {
    using lwf::linuxplatform::hotkey::TestGrab;
    switch (reply.grab) {
        case TestGrab::Grabbed:
            return "grabbed and ready";
        case TestGrab::Conflict:
            return "conflicts with another app on " + reply.conflict_keys;
        case TestGrab::NotGrabbed:
            if (key == "hotkey_cancel") {
                return "grabbed only while dictating - press it anyway";
            }
            return "not grabbed (another app may own it, or the layout lacks the key)";
    }
    return std::string();
}

// Issue #85: the user-facing reason of a reply outside the test vocabulary.
std::string TestRefusalReason(const std::string& reply, const std::string& key) {
    if (reply.empty()) {
        return "no reply from the daemon";
    }
    // The server's exact refusal for a token ParseCommandLine does not know:
    // a reachable same-uid daemon says this to `test-hotkey` only when it
    // was built before the command existed.
    if (reply == "err: unknown command") {
        return "the running daemon is too old for chord testing (test-hotkey) - restart it "
               "after upgrading";
    }
    if (reply == "err: unknown key") {
        return "that setting is not a chord";
    }
    if (reply == "err: no hotkey backend") {
        return "the daemon has no X11 hotkey backend (evdev session or Wayland)";
    }
    if (reply == "err: no binding") {
        // An empty value means "unbound" for every optional chord; only
        // hotkey_ptt falls back to the legacy single key, so for that key
        // the config itself is unreadable.
        if (key == "hotkey_ptt") {
            return "the push-to-talk chord could not be read from the config (check hotkey_ptt)";
        }
        return "that setting has no chord to test (its value is empty - unbound)";
    }
    return reply;
}

}  // namespace

void SettingsMenuModel::SetLearnCommandSender(LearnCommandSender sender) {
    learn_sender_ = std::move(sender);
}

void SettingsMenuModel::SetLearnStatusReader(LearnStatusReader reader) {
    learn_status_reader_ = std::move(reader);
}

void SettingsMenuModel::SetClock(Clock clock) {
    clock_ = std::move(clock);
}

void SettingsMenuModel::SetTestCommandSender(TestCommandSender sender) {
    test_sender_ = std::move(sender);
}

std::int64_t SettingsMenuModel::ClockNow() const {
    return clock_ ? clock_() : lwf::linuxplatform::SteadyNowMs();
}

std::string SettingsMenuModel::CaptureRowValue(const std::string& key) const {
    if (key != learn_key_) {
        return "press Enter, then the new chord";
    }
    switch (learn_state_) {
        case LearnState::Idle:
            return "press Enter, then the new chord";
        case LearnState::Waiting:
            return "press the new hotkey now...";
        case LearnState::Learned:
            return "set to " + lwf::linuxplatform::hotkey::DisplayChord(learn_detail_);
        case LearnState::Failed:
            return "failed: " + learn_detail_;
        case LearnState::Conflict:
            return "shadows a hotkey - Enter keeps, Esc cancels";
    }
    return std::string();
}

std::string SettingsMenuModel::TestRowValue(const std::string& key) const {
    if (key != test_key_ || test_state_ == TestState::Idle) {
        return "press Enter, then the chord";
    }
    switch (test_state_) {
        case TestState::Idle:
            return "press Enter, then the chord";
        case TestState::Testing:
            return "press the chord (" + test_detail_ + ")";
        case TestState::Fired:
            return "the chord fired";
        case TestState::NotSeen:
            return "not seen - try again";
        case TestState::Failed:
            return "failed: " + test_detail_;
    }
    return std::string();
}

std::string SettingsMenuModel::LearnStatusLine() const {
    switch (learn_state_) {
        case LearnState::Idle:
            return std::string();
        case LearnState::Waiting:
            // The countdown is the daemon's own learn budget from the send
            // (the listener's constant, so the hint cannot drift from what
            // the daemon does); the hold window is rendered the same way.
            return "Press the new hotkey (" +
                   std::to_string(SecondsLeft(ClockNow(), learn_sent_at_ms_ + kLearnModeTimeoutMs)) +
                   " s left); Esc cancels; a modifier held " +
                   FormatLearnDuration(kModifierOnlyHoldMs) + " binds";
        case LearnState::Learned:
            return "Hotkey set to " + lwf::linuxplatform::hotkey::DisplayChord(learn_detail_);
        case LearnState::Failed:
            return "Hotkey capture failed: " + learn_detail_;
        case LearnState::Conflict:
            return lwf::linuxplatform::hotkey::DisplayChord(learn_detail_) + " shadows " +
                   lwf::linuxplatform::hotkey::JoinChordConflicts(learn_conflicts_) +
                   " - Enter keeps it, Esc cancels";
    }
    return std::string();
}

std::string SettingsMenuModel::TestStatusLine() const {
    switch (test_state_) {
        case TestState::Idle:
            return std::string();
        case TestState::Testing:
            // The cancel chord is usually Escape, and the daemon grabs it for
            // the test's window, so pressing it then fires the test instead
            // of reaching the TUI; the hint has to be true in both cases.
            return std::string("Press the ") + lwf::linuxplatform::hotkey::ChordKeyLabel(test_key_) +
                   " now - " + test_detail_ + " (" +
                   std::to_string(SecondsLeft(
                       ClockNow(), test_armed_at_ms_ + lwf::linuxplatform::hotkey::kChordTestWindowMs)) +
                   " s left; Esc cancels, or fires the test when Esc is the chord being tested)";
        case TestState::Fired:
            return "The chord fired";
        case TestState::NotSeen:
            return "The chord was not seen - press it within seconds of Enter, or try again";
        case TestState::Failed:
            return "Chord test failed: " + test_detail_;
    }
    return std::string();
}

void SettingsMenuModel::SetLearnState(LearnState state, std::string detail) {
    learn_state_ = state;
    learn_detail_ = std::move(detail);
    if (state != LearnState::Conflict) {
        learn_conflicts_.clear();
    }
    RefreshItemRows();
}

void SettingsMenuModel::SetTestState(TestState state, std::string detail) {
    test_state_ = state;
    test_detail_ = std::move(detail);
    RefreshItemRows();
}

void SettingsMenuModel::BeginHotkeyCapture() {
    BeginHotkeyCapture(std::string(lwf::linuxplatform::hotkey::kDefaultChordKey));
}

void SettingsMenuModel::BeginHotkeyCapture(const std::string& key) {
    if (!learn_sender_) {
        learn_key_ = key;
        SetLearnState(LearnState::Failed, "hotkey capture is not wired in this build");
        return;
    }
    // INVARIANT: Waiting implies a clean model. Every poll re-reads
    // config.json into the store, which would silently discard unsaved
    // edits (and the dirty flags would then lie about them), and nothing
    // can dirty the model while Waiting - Apply swallows every action.
    if (dirty_) {
        learn_key_ = key;
        SetLearnState(LearnState::Failed,
                      "save or reload unsaved settings first (F2 / r)");
        return;
    }
    // The baseline is taken from the FILE, not from the store as the TUI
    // last loaded it: the daemon rewrites config.json, so a change made
    // outside the TUI since that load would otherwise read as this
    // capture's chord - and a later F2 would write the stale value back.
    // The model is clean here, so re-reading discards nothing.
    store_.Load();
    SetLearnState(LearnState::Idle, std::string());
    learn_key_ = key;
    hotkey_at_begin_ = store_.GetString(key);
    // Stamped before the send: the daemon stamps the outcome when it
    // processes the request, which is after this on the same clock, and a
    // line stamped before it belongs to an earlier capture.
    learn_sent_at_ms_ = ClockNow();
    // The ack only says the command entered the daemon's queue; the outcome
    // arrives through the status file (or, from an older daemon, through
    // the chord changing on disk).
    const std::string refusal = learn_sender_(key);
    if (!refusal.empty()) {
        SetLearnState(LearnState::Failed, refusal);
        return;
    }
    // The window starts NOW, with the (blocking) send behind us: a slow ack
    // must not consume part of the time the daemon has to capture in.
    learn_deadline_ms_ = ClockNow() + kHotkeyCaptureWindowMs;
    SetLearnState(LearnState::Waiting, std::string());
}

void SettingsMenuModel::PollHotkeyCapture() {
    if (learn_state_ != LearnState::Waiting) {
        return;
    }
    // The daemon's line decides whenever it has one for THIS capture: the
    // stamp test rejects the outcome of an earlier capture that is still
    // in the file (see os/LinuxLearnStatus.h).
    if (learn_status_reader_) {
        const std::optional<lwf::linuxplatform::LearnStatus> status = learn_status_reader_();
        // Bounded on both sides: >= the send rejects an earlier capture's
        // line; <= send + window rejects a line from before a reboot (the
        // monotonic clock restarts at boot - see os/LinuxLearnStatus.h).
        if (status.has_value() && lwf::linuxplatform::IsLearnStatusForCapture(
                                      *status, learn_sent_at_ms_, kHotkeyCaptureWindowMs)) {
            ApplyLearnStatus(*status);
            return;
        }
    }
    // No status line (a daemon built before #81, or the file could not be
    // written): the chord itself is the signal. The change is checked
    // before the deadline: a write the daemon made at the last moment is
    // still a capture. An empty value is never a chord - a corrupt or
    // reverted config must not read as "learned".
    const std::string current = store_.GetString(learn_key_);
    if (!current.empty() && current != hotkey_at_begin_) {
        SetLearnState(LearnState::Learned, current);
        return;
    }
    if (ClockNow() >= learn_deadline_ms_) {
        // The daemon writes the chord it captured, so an unchanged value
        // means none was - except that pressing the CURRENT hotkey again
        // captures it unchanged; say so instead of blaming the user for
        // not pressing anything.
        SetLearnState(LearnState::Failed,
                      "no chord captured (pressing the current hotkey again changes "
                      "nothing)");
    }
}

void SettingsMenuModel::ApplyLearnStatus(const lwf::linuxplatform::LearnStatus& status) {
    using lwf::linuxplatform::LearnOutcome;
    switch (status.outcome) {
        case LearnOutcome::Captured:
            // The daemon saves the chord BEFORE it publishes `captured`, so
            // a reload here always finds it. The frontend reloaded before
            // this poll; if the daemon's rename landed after that reload,
            // the store still held the OLD chord while the state said
            // Learned - and a later F2 would have written the old chord
            // back. Waiting implies a clean model, so the reload discards
            // nothing. RefreshItemRows below then shows the chord.
            store_.Load();
            SetLearnState(LearnState::Learned, status.detail);
            return;
        case LearnOutcome::Conflict: {
            // Issue #85: the daemon saved nothing; the chord is shown with
            // the bindings it shadows, computed here against the same file
            // the daemon consulted, and Enter keeps it through the store.
            store_.Load();
            const std::optional<Binding> chord =
                HotkeyBinding::Parse(status.detail, BindingRole::PushToTalk);
            if (!chord.has_value()) {
                SetLearnState(LearnState::Failed, "the captured chord could not be read");
                return;
            }
            learn_conflicts_ = lwf::linuxplatform::hotkey::FindChordConflicts(
                learn_key_, *chord, store_);
            if (learn_conflicts_.empty()) {
                // The other binding changed under the capture (saved from
                // elsewhere): nothing to warn about any more.
                SetLearnState(LearnState::Conflict, status.detail);
                return;
            }
            SetLearnState(LearnState::Conflict, status.detail);
            return;
        }
        case LearnOutcome::Cancelled:
            // The listener's own Escape exit; the same word the TUI uses
            // when Esc reaches it directly.
            SetLearnState(LearnState::Failed, "cancelled");
            return;
        case LearnOutcome::TimedOut:
            SetLearnState(LearnState::Failed, "no chord captured (the learn session timed out)");
            return;
        case LearnOutcome::Ended:
            // Escape or the budget - the listener keeps which to itself.
            SetLearnState(LearnState::Failed, "capture ended without a chord");
            return;
        case LearnOutcome::Ignored:
            SetLearnState(LearnState::Failed, status.detail);
            return;
    }
}

void SettingsMenuModel::CancelHotkeyCapture() {
    if (learn_state_ != LearnState::Waiting) {
        return;
    }
    SetLearnState(LearnState::Failed, "cancelled");
}

void SettingsMenuModel::KeepConflictingChord() {
    if (learn_state_ != LearnState::Conflict) {
        return;
    }
    // The same write a chord typed into the row performs (CommitEditor), so
    // the keep is saved and applied exactly like a typed edit: F2 persists
    // and SIGHUPs the daemon, whose reload applies the hot keys live.
    store_.SetString(learn_key_, learn_detail_);
    dirty_ = true;
    MarkKeyDirty(learn_key_);
    SetLearnState(LearnState::Learned, learn_detail_);
    // The store got the stored text above; the sentence shows the keys.
    status_ = lwf::linuxplatform::hotkey::ChordKeyLabel(learn_key_) + std::string(" set to ") +
              lwf::linuxplatform::hotkey::DisplayChord(learn_detail_) + " - F2 saves and applies it";
}

void SettingsMenuModel::CancelConflictingChord() {
    if (learn_state_ != LearnState::Conflict) {
        return;
    }
    SetLearnState(LearnState::Failed, "cancelled - the previous chord stays");
}

bool SettingsMenuModel::RunRowAction(const ItemRow& row) {
    if (!row.is_action) {
        return false;
    }
    if (row.action == ItemRow::RowAction::Capture) {
        BeginHotkeyCapture(row.action_key);
    } else if (row.action == ItemRow::RowAction::Test) {
        BeginChordTest(row.action_key);
    }
    return true;
}

void SettingsMenuModel::BeginChordTest(const std::string& key) {
    test_key_ = key;
    if (!test_sender_) {
        SetTestState(TestState::Failed, "chord test is not wired in this build");
        return;
    }
    const std::string reply = test_sender_(key);
    const std::optional<lwf::linuxplatform::hotkey::TestReply> parsed =
        lwf::linuxplatform::hotkey::ParseTestReply(reply);
    if (!parsed.has_value()) {
        SetTestState(TestState::Failed, TestRefusalReason(reply, key));
        return;
    }
    ApplyTestReply(*parsed);
}

void SettingsMenuModel::ApplyTestReply(const lwf::linuxplatform::hotkey::TestReply& reply) {
    using lwf::linuxplatform::hotkey::TestReplyKind;
    switch (reply.kind) {
        case TestReplyKind::Testing:
            test_detail_ = TestingText(reply, test_key_);
            // The daemon's window from now; the margin covers the frontend's
            // poll interval and the daemon's own pass.
            test_armed_at_ms_ = ClockNow();
            test_deadline_ms_ = test_armed_at_ms_ + lwf::linuxplatform::hotkey::kChordTestWindowMs + 1000;
            SetTestState(TestState::Testing, test_detail_);
            return;
        case TestReplyKind::Waiting:
            // A test the daemon still holds (Esc here ends the TUI's wait,
            // not the daemon's): keep following it.
            test_armed_at_ms_ = ClockNow() - (lwf::linuxplatform::hotkey::kChordTestWindowMs -
                                              static_cast<std::int64_t>(reply.seconds_left) * 1000);
            test_deadline_ms_ = ClockNow() +
                                static_cast<std::int64_t>(reply.seconds_left) * 1000 + 1000;
            if (test_state_ != TestState::Testing || test_detail_.empty()) {
                SetTestState(TestState::Testing, "press the chord");
            }
            return;
        case TestReplyKind::Fired:
            SetTestState(TestState::Fired, std::string());
            return;
        case TestReplyKind::NotSeen:
            SetTestState(TestState::NotSeen, std::string());
            return;
    }
}

void SettingsMenuModel::PollChordTest() {
    if (test_state_ != TestState::Testing) {
        return;
    }
    if (ClockNow() >= test_deadline_ms_) {
        SetTestState(TestState::Failed, "the daemon stopped answering during the test");
        return;
    }
    const std::string reply = test_sender_(test_key_);
    const std::optional<lwf::linuxplatform::hotkey::TestReply> parsed =
        lwf::linuxplatform::hotkey::ParseTestReply(reply);
    if (!parsed.has_value()) {
        SetTestState(TestState::Failed, TestRefusalReason(reply, test_key_));
        return;
    }
    ApplyTestReply(*parsed);
}

void SettingsMenuModel::CancelChordTest() {
    if (test_state_ != TestState::Testing) {
        return;
    }
    SetTestState(TestState::Idle, std::string());
}

std::vector<std::string> SettingsMenuModel::TailFile(const std::string& path,
                                                     std::size_t max_lines) {
    std::ifstream file(path);
    if (!file.is_open()) {
        return {};
    }
    std::vector<std::string> tail;
    std::vector<std::string> window(max_lines);
    std::size_t next = 0;
    bool wrapped = false;
    std::string line;
    while (std::getline(file, line)) {
        window[next] = line;
        next = (next + 1) % max_lines;
        if (next == 0) {
            wrapped = true;
        }
    }
    tail.reserve(wrapped ? max_lines : next);
    const std::size_t start = wrapped ? next : 0;
    const std::size_t count = wrapped ? max_lines : next;
    for (std::size_t offset = 0; offset < count; ++offset) {
        tail.push_back(window[(start + offset) % max_lines]);
    }
    return tail;
}
