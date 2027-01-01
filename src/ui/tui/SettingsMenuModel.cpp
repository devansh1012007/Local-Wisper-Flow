#include "ui/tui/SettingsMenuModel.h"
#include "os/LinuxSecrets.h"

#include "core/ConsentGate.h"
#include "core/HotkeyBinding.h"
#include "os/LinuxKeysym.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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
           key == "first_run" || key == "theme";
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

std::string LowerTrimAscii(const std::string& raw) {
    const std::size_t begin = raw.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return std::string();
    }
    const std::size_t end = raw.find_last_not_of(" \t\r\n");
    std::string out = raw.substr(begin, end - begin + 1);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string CanonicalizeHotkeyForConflict(const std::string& raw, const std::string& key) {
    const std::string trimmed = LowerTrimAscii(raw);
    if (trimmed.empty()) {
        return std::string();
    }
    if (const auto role = lwf::linuxhotkey::BindingRoleForKey(key); role.has_value()) {
        if (const auto parsed = HotkeyBinding::Parse(raw, *role); parsed.has_value()) {
            return LowerTrimAscii(HotkeyBinding::Serialize(*parsed));
        }
    }
    // Fallback: remove spaces around '+' so "Ctrl + Shift + V" == "ctrl+shift+v".
    std::string compact;
    compact.reserve(trimmed.size());
    for (std::size_t i = 0; i < trimmed.size(); ++i) {
        const char c = trimmed[i];
        if (c == ' ' || c == '\t') {
            continue;
        }
        compact += c;
    }
    return compact;
}

std::optional<std::string> SchemaDefaultString(const std::string& key) {
    for (const auto& entry : SettingsStore::Schema()) {
        if (key == entry.key && entry.type == SettingsStore::Type::String) {
            return entry.default_string != nullptr ? std::string(entry.default_string)
                                                   : std::string();
        }
    }
    return std::nullopt;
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
                item_rows_.push_back(std::move(row));
                // Issue #81: the capture action rides right under the chord
                // it sets. It is not a schema key (empty key, is_action), so
                // the group-coverage contract over config keys is untouched.
                if (key == "hotkey_ptt") {
                    ItemRow action;
                    action.label = "Capture Hotkey";
                    action.value = LearnRowValue();
                    action.is_action = true;
                    item_rows_.push_back(std::move(action));
                }
                break;
            }
        }
    }
    for (ItemRow& r : item_rows_) {
        r.is_dirty = !r.is_action && dirty_keys_.count(r.key) > 0;
    }
    AnnotateHotkeyConflicts();
}

void SettingsMenuModel::AnnotateHotkeyConflicts() {
    std::vector<std::pair<std::size_t, std::string>> canonical;
    for (std::size_t i = 0; i < item_rows_.size(); ++i) {
        item_rows_[i].has_conflict = false;
        item_rows_[i].conflict_note.clear();
        if (item_rows_[i].is_action || !lwf::linuxhotkey::IsCaptureHotkeyKey(item_rows_[i].key)) {
            continue;
        }
        const std::string norm = CanonicalizeHotkeyForConflict(item_rows_[i].value,
                                                               item_rows_[i].key);
        if (!norm.empty()) {
            canonical.emplace_back(i, norm);
        }
    }
    for (std::size_t a = 0; a < canonical.size(); ++a) {
        for (std::size_t b = 0; b < canonical.size(); ++b) {
            if (a == b || canonical[a].second != canonical[b].second) {
                continue;
            }
            ItemRow& row = item_rows_[canonical[a].first];
            const std::string& other_key = item_rows_[canonical[b].first].key;
            row.has_conflict = true;
            if (!row.conflict_note.empty()) {
                row.conflict_note += ", ";
            } else {
                row.conflict_note = "conflicts with ";
            }
            row.conflict_note += other_key;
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
    picker_kind_ = PickerKind::MicDevice;
    picker_key_ = "mic_device";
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
            picker_rows_[i].is_current = true;
            picker_cursor_ = static_cast<int>(i);
            break;
        }
    }
    picker_filter_.clear();
    RebuildPickerFilter();
    page_ = Page::Picker;
    status_ = "pick the microphone - Enter selects, r refreshes, t types name, Esc cancels";
}

std::string SettingsMenuModel::RefreshDevicePicker(const std::vector<std::string>& devices) {
    capture_devices_ = devices;
    if (page_ == Page::Picker && picker_kind_ == PickerKind::MicDevice) {
        const std::string previous = PickerSelectedValue();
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
        const std::string stored = store_.GetString("mic_device");
        picker_cursor_ = 0;
        for (std::size_t i = 0; i < picker_rows_.size(); ++i) {
            if (picker_rows_[i].value == stored) {
                picker_rows_[i].is_current = true;
            }
            if (picker_rows_[i].value == previous) {
                picker_cursor_ = static_cast<int>(i);
            }
        }
        RebuildPickerFilter();
    }
    status_ = capture_devices_.empty()
                  ? "refreshed: no capture devices found (press t to type a device name)"
                  : "refreshed: " + std::to_string(capture_devices_.size()) + " capture device(s)";
    return status_;
}

void SettingsMenuModel::SwitchMicPickerToTextEditor() {
    if (page_ != Page::Picker || picker_kind_ != PickerKind::MicDevice) {
        return;
    }
    editor_mode_ = EditorMode::ConfigKey;
    editor_masked_ = false;
    editor_key_ = "mic_device";
    editor_draft_ = store_.GetString("mic_device");
    editor_cursor_ = editor_draft_.size();
    editor_error_.clear();
    page_ = Page::Editor;
    status_ = "type the exact microphone device name - Enter saves, Esc cancels";
}

void SettingsMenuModel::SetEnvChecker(EnvCheckFn fn) {
    env_checker_ = std::move(fn);
}

void SettingsMenuModel::SetSecretCallbacks(SecretReadFn reader, SecretSaveFn saver) {
    secret_reader_ = std::move(reader);
    secret_saver_ = std::move(saver);
}

void SettingsMenuModel::SetCleanupPromptCallbacks(PromptLoadFn loader, PromptSaveFn saver) {
    prompt_loader_ = std::move(loader);
    prompt_saver_ = std::move(saver);
}

void SettingsMenuModel::OpenCleanupPromptPicker() {
    if (prompt_loader_) {
        prompt_store_ = prompt_loader_();
    }
    picker_kind_ = PickerKind::CleanupPrompt;
    picker_key_ = "cleanup_prompt";
    picker_rows_.clear();
    const auto all = lwf::prompts::AllPrompts(prompt_store_);
    int active_idx = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto& e = all[i];
        std::string label;
        if (e.id == prompt_store_.active_id) {
            label += "[active] ";
            active_idx = static_cast<int>(i);
        }
        label += e.name;
        if (!e.built_in) {
            label += " [custom]";
        }
        if (!e.prompt.empty()) {
            label += " - " + FitEllipsis(e.prompt, 44);
        }
        picker_rows_.push_back(PickerRow{std::move(label), e.id});
    }
    if (active_idx >= 0 && active_idx < static_cast<int>(picker_rows_.size())) {
        picker_rows_[static_cast<std::size_t>(active_idx)].is_current = true;
    }
    picker_rows_.push_back(PickerRow{"+ Add new custom cleanup prompt...", kPromptAddNew});
    picker_cursor_ = active_idx;
    picker_filter_.clear();
    RebuildPickerFilter();
    page_ = Page::Picker;
    status_ = "Enter: activate/add | e: edit custom | x: delete custom | Esc: back (applies live)";
}

void SettingsMenuModel::EditSelectedPrompt() {
    if (page_ != Page::Picker || picker_kind_ != PickerKind::CleanupPrompt) {
        return;
    }
    if (picker_cursor_ < 0 || picker_cursor_ >= static_cast<int>(picker_rows_.size())) {
        return;
    }
    const std::string id = picker_rows_[picker_cursor_].value;
    if (id == kPromptAddNew) {
        CommitPickerSelection();
        return;
    }
    for (const auto& entry : prompt_store_.custom) {
        if (entry.id == id) {
            editing_prompt_id_ = id;
            editor_key_ = "Edit prompt: " + entry.name;
            editor_draft_ = entry.prompt;
            editor_cursor_ = editor_draft_.size();
            editor_error_.clear();
            editor_masked_ = false;
            editor_mode_ = EditorMode::PromptEditText;
            page_ = Page::Editor;
            status_ = "edit custom prompt text (Enter saves & applies live, Esc cancels)";
            return;
        }
    }
    status_ = "built-in presets are read-only; select '+ Add new custom cleanup prompt...'";
}

void SettingsMenuModel::DeleteSelectedPrompt() {
    if (page_ != Page::Picker || picker_kind_ != PickerKind::CleanupPrompt) {
        return;
    }
    if (picker_cursor_ < 0 || picker_cursor_ >= static_cast<int>(picker_rows_.size())) {
        return;
    }
    const std::string id = picker_rows_[picker_cursor_].value;
    std::string err;
    if (!lwf::prompts::DeleteCustomPrompt(prompt_store_, id, err)) {
        status_ = err.empty() ? "only custom prompts can be deleted" : err;
        return;
    }
    if (prompt_saver_) {
        std::string save_err;
        if (!prompt_saver_(prompt_store_, save_err)) {
            status_ = save_err.empty() ? "failed to save cleanup_prompts.json" : save_err;
            return;
        }
    }
    OpenCleanupPromptPicker();
    status_ = "custom prompt deleted (active: " + lwf::prompts::ActivePromptName(prompt_store_) + ")";
}

void SettingsMenuModel::SetDaemonLearnAvailable(bool available) {
    daemon_learn_available_ = available;
    RefreshItemRows();
}

void SettingsMenuModel::OpenApiKeyPicker() {
    picker_rows_.clear();
    picker_kind_ = PickerKind::ApiKey;
    picker_key_ = "api_keys";
    for (const auto& spec : lwf::secrets::KnownApiKeys()) {
        std::string val;
        if (secret_reader_) {
            val = secret_reader_(spec.env_name);
        } else if (const char* env_val = std::getenv(spec.env_name.c_str())) {
            val = env_val;
        }
        PickerRow pr;
        pr.value = spec.env_name;
        pr.label = spec.label + " (" + spec.env_name + ") [" + lwf::secrets::MaskSecret(val) + "]";
        picker_rows_.push_back(std::move(pr));
    }
    picker_cursor_ = 0;
    picker_filter_.clear();
    RebuildPickerFilter();
    page_ = Page::Picker;
    status_ = "Enter: set/update key in secrets.env (0600) | Esc: back (never touches config.json)";
}

bool SettingsMenuModel::IsEnvSet(const char* name) const {
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    if (env_checker_) {
        return env_checker_(name);
    }
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0';
}

void SettingsMenuModel::SetLanguageFetchFn(LanguageFetchFn fn) {
    language_fetch_fn_ = std::move(fn);
}

void SettingsMenuModel::OpenLanguagePicker(const std::string& target_key,
                                           const std::string& provider) {
    picker_kind_ = PickerKind::Language;
    picker_key_ = target_key;
    language_picker_provider_ = lwf::stt::NormalizeProviderName(provider);
    const lwf::stt::ProviderLanguageList list =
        language_fetch_fn_
            ? language_fetch_fn_(language_picker_provider_)
            : lwf::stt::FetchProviderLanguages(language_picker_provider_, "", nullptr);
    language_picker_note_ = list.status_note;
    picker_rows_.clear();
    const std::string current = store_.GetString(target_key);
    int selected_idx = 0;
    bool found_current = false;
    for (const auto& opt : list.options) {
        std::string label = (opt.label == opt.code)
                                ? opt.code
                                : (opt.label + " (" + opt.code + ")");
        if (!current.empty() && opt.code == current) {
            selected_idx = static_cast<int>(picker_rows_.size());
            found_current = true;
        }
        picker_rows_.push_back(PickerRow{std::move(label), opt.code});
    }
    if (!current.empty() && !found_current) {
        selected_idx = static_cast<int>(picker_rows_.size());
        picker_rows_.push_back(PickerRow{"Current custom: " + current, current});
    }
    if (selected_idx >= 0 && selected_idx < static_cast<int>(picker_rows_.size())) {
        picker_rows_[static_cast<std::size_t>(selected_idx)].is_current = true;
    }
    picker_rows_.push_back(PickerRow{"Custom language / code...", kLanguageCustom});
    picker_cursor_ = selected_idx;
    picker_filter_.clear();
    RebuildPickerFilter();
    page_ = Page::Picker;
    status_ = language_picker_note_.empty()
                  ? "pick language - Enter selects, r refreshes, t custom code, Esc cancels"
                  : language_picker_note_;
}

std::string SettingsMenuModel::RefreshLanguagePicker() {
    if (page_ != Page::Picker || picker_kind_ != PickerKind::Language) {
        return {};
    }
    OpenLanguagePicker(picker_key_, language_picker_provider_);
    return status_;
}

void SettingsMenuModel::SwitchLanguagePickerToTextEditor() {
    if (page_ != Page::Picker || picker_kind_ != PickerKind::Language) {
        return;
    }
    editor_mode_ = EditorMode::ConfigKey;
    editor_masked_ = false;
    editor_key_ = picker_key_;
    editor_draft_ = store_.GetString(picker_key_);
    editor_cursor_ = editor_draft_.size();
    editor_error_.clear();
    page_ = Page::Editor;
    status_ = "type a custom language or code (e.g. en, hi-IN, auto) - Enter commits, Esc cancels";
}

void SettingsMenuModel::OpenProviderPicker() {
    picker_kind_ = PickerKind::SttProvider;
    picker_key_ = "stt_provider";
    picker_rows_.clear();
    picker_rows_.push_back(PickerRow{"local (on-device)", "local"});
    for (const std::string& provider : KnownCloudProviders()) {
        const char* env_name = ApiKeyEnvFor(provider);
        const bool is_set = IsEnvSet(env_name);
        std::string label = provider;
        if (env_name != nullptr && env_name[0] != '\0') {
            label += " (" + std::string(env_name) + ": " + (is_set ? "set" : "not set") + ")";
        }
        picker_rows_.push_back(PickerRow{std::move(label), provider});
    }
    const std::string current = LowerTrimAscii(store_.GetString("stt_provider"));
    picker_cursor_ = 0;
    for (std::size_t i = 0; i < picker_rows_.size(); ++i) {
        if (picker_rows_[i].value == current) {
            picker_rows_[i].is_current = true;
            picker_cursor_ = static_cast<int>(i);
            break;
        }
    }
    picker_filter_.clear();
    RebuildPickerFilter();
    page_ = Page::Picker;
    status_ = "pick STT provider - Enter selects, K manages API keys, Esc cancels";
}

std::vector<SettingsMenuModel::PickerRow> SettingsMenuModel::HotkeyPresetsForKey(
    const std::string& key) {
    std::vector<PickerRow> rows;
    if (key == "hotkey_ptt") {
        rows.push_back(PickerRow{"Right Alt", "RightAlt"});
        rows.push_back(PickerRow{"Caps Lock", "CapsLock"});
        rows.push_back(PickerRow{"Ctrl+Space", "Ctrl+Space"});
        rows.push_back(PickerRow{"Ctrl+Shift+Space", "Ctrl+Shift+Space"});
        rows.push_back(PickerRow{"Super+Space", "Super+Space"});
        rows.push_back(PickerRow{"F9", "F9"});
    } else if (key == "hotkey_handsfree") {
        rows.push_back(PickerRow{"Ctrl+Shift+Space", "Ctrl+Shift+Space"});
        rows.push_back(PickerRow{"Alt+Space", "Alt+Space"});
        rows.push_back(PickerRow{"Super+H", "Super+H"});
        rows.push_back(PickerRow{"F10", "F10"});
    } else if (key == "hotkey_cancel") {
        rows.push_back(PickerRow{"Escape", "Escape"});
        rows.push_back(PickerRow{"Ctrl+Escape", "Ctrl+Escape"});
        rows.push_back(PickerRow{"F12", "F12"});
    } else if (key == "hotkey_command") {
        rows.push_back(PickerRow{"Ctrl+Alt+Space", "Ctrl+Alt+Space"});
        rows.push_back(PickerRow{"Super+K", "Super+K"});
        rows.push_back(PickerRow{"F11", "F11"});
    } else if (key == "hotkey_paste_last") {
        rows.push_back(PickerRow{"Ctrl+Shift+V", "Ctrl+Shift+V"});
        rows.push_back(PickerRow{"Alt+V", "Alt+V"});
        rows.push_back(PickerRow{"Super+V", "Super+V"});
        rows.push_back(PickerRow{"F8", "F8"});
    }
    rows.push_back(PickerRow{"Type custom chord...", kPresetCustom});
    rows.push_back(PickerRow{"Clear binding (unbind)", kPresetClear});
    rows.push_back(PickerRow{"Reset to default", kPresetDefault});
    return rows;
}

void SettingsMenuModel::OpenHotkeyPresetPicker(const std::string& key) {
    picker_kind_ = PickerKind::HotkeyPreset;
    picker_key_ = key;
    picker_rows_ = HotkeyPresetsForKey(key);
    const std::string current_norm = CanonicalizeHotkeyForConflict(store_.GetString(key), key);
    picker_cursor_ = 0;
    if (!current_norm.empty()) {
        for (std::size_t i = 0; i < picker_rows_.size(); ++i) {
            if (picker_rows_[i].value == kPresetCustom ||
                picker_rows_[i].value == kPresetClear ||
                picker_rows_[i].value == kPresetDefault) {
                continue;
            }
            if (CanonicalizeHotkeyForConflict(picker_rows_[i].value, key) == current_norm) {
                picker_rows_[i].is_current = true;
                picker_cursor_ = static_cast<int>(i);
                break;
            }
        }
    }
    picker_filter_.clear();
    RebuildPickerFilter();
    page_ = Page::Picker;
    status_ = "pick preset for " + key + " - Enter selects, Esc cancels";
}

void SettingsMenuModel::ClearHotkeyKey(const std::string& key) {
    if (!lwf::linuxhotkey::IsCaptureHotkeyKey(key)) {
        return;
    }
    store_.SetString(key, "");
    dirty_ = true;
    MarkKeyDirty(key);
    status_ = key + " cleared (unbound)";
    RefreshItemRows();
}

void SettingsMenuModel::ResetHotkeyKeyToDefault(const std::string& key) {
    if (!lwf::linuxhotkey::IsCaptureHotkeyKey(key)) {
        return;
    }
    const auto def = SchemaDefaultString(key);
    if (!def.has_value()) {
        return;
    }
    store_.SetString(key, *def);
    dirty_ = true;
    MarkKeyDirty(key);
    status_ = key + " reset to default (" + (def->empty() ? "unbound" : *def) + ")";
    RefreshItemRows();
}

void SettingsMenuModel::SetRestartFn(RestartFn fn) {
    restart_fn_ = std::move(fn);
}

void SettingsMenuModel::SetSleepDaemonFn(RestartFn fn) {
    sleep_daemon_fn_ = std::move(fn);
}

void SettingsMenuModel::SetQuitDaemonFn(RestartFn fn) {
    quit_daemon_fn_ = std::move(fn);
}

std::string SettingsMenuModel::ExecuteRestart() {
    page_ = (restart_return_page_ == Page::ConfirmRestart) ? Page::Groups : restart_return_page_;
    if (!restart_fn_) {
        status_ = "restart is not available in this build";
        return status_;
    }
    const auto [ok, msg] = restart_fn_();
    if (!msg.empty()) {
        status_ = msg;
    } else {
        status_ = ok ? "daemon restart requested" : "daemon restart failed";
    }
    return status_;
}

std::string SettingsMenuModel::ResolveConfirmRestart(bool save_succeeded) {
    if (!save_succeeded) {
        status_ = "save failed; restart cancelled (changes still unsaved)";
        return status_;
    }
    return ExecuteRestart();
}

std::string SettingsMenuModel::DiscardAndRestart() {
    dirty_ = false;
    dirty_keys_.clear();
    quit_armed_ = false;
    reload_armed_ = false;
    RefreshItemRows();
    return ExecuteRestart();
}

std::string SettingsMenuModel::CancelConfirmRestart() {
    page_ = (restart_return_page_ == Page::ConfirmRestart) ? Page::Groups : restart_return_page_;
    status_ = "restart cancelled";
    return status_;
}

void SettingsMenuModel::RebuildPickerFilter() {
    picker_filtered_indices_.clear();
    const std::string needle = LowerTrimAscii(picker_filter_);
    for (std::size_t i = 0; i < picker_rows_.size(); ++i) {
        if (needle.empty()) {
            picker_filtered_indices_.push_back(static_cast<int>(i));
            continue;
        }
        const std::string hay_label = LowerTrimAscii(picker_rows_[i].label);
        const std::string hay_val = LowerTrimAscii(picker_rows_[i].value);
        if (hay_label.find(needle) != std::string::npos ||
            hay_val.find(needle) != std::string::npos) {
            picker_filtered_indices_.push_back(static_cast<int>(i));
        }
    }
    if (picker_filtered_indices_.empty()) {
        picker_cursor_ = -1;
        return;
    }
    if (std::find(picker_filtered_indices_.begin(), picker_filtered_indices_.end(),
                  picker_cursor_) == picker_filtered_indices_.end()) {
        picker_cursor_ = picker_filtered_indices_.front();
    }
}

void SettingsMenuModel::SetPickerFilter(const std::string& filter) {
    picker_filter_ = filter;
    RebuildPickerFilter();
}

void SettingsMenuModel::PickerFilterInsertByte(char byte) {
    picker_filter_.push_back(byte);
    RebuildPickerFilter();
}

bool SettingsMenuModel::PickerFilterBackspace() {
    if (picker_filter_.empty()) {
        return false;
    }
    std::size_t pos = picker_filter_.size() - 1;
    while (pos > 0 && (static_cast<unsigned char>(picker_filter_[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    picker_filter_.erase(pos);
    RebuildPickerFilter();
    return true;
}

void SettingsMenuModel::ClearPickerFilter() {
    if (picker_filter_.empty()) {
        return;
    }
    picker_filter_.clear();
    RebuildPickerFilter();
}

void SettingsMenuModel::MovePickerCursor(int delta, int page_delta) {
    if (picker_filtered_indices_.empty()) {
        picker_cursor_ = -1;
        return;
    }
    int vis_pos = 0;
    for (std::size_t i = 0; i < picker_filtered_indices_.size(); ++i) {
        if (picker_filtered_indices_[i] == picker_cursor_) {
            vis_pos = static_cast<int>(i);
            break;
        }
    }
    const int vis_count = static_cast<int>(picker_filtered_indices_.size());
    const int step = (page_delta != 0) ? page_delta : delta;
    vis_pos = std::clamp(vis_pos + step, 0, vis_count - 1);
    picker_cursor_ = picker_filtered_indices_[static_cast<std::size_t>(vis_pos)];
}

void SettingsMenuModel::CommitPickerSelection() {
    if (picker_filtered_indices_.empty() && !picker_rows_.empty()) {
        page_ = Page::Picker;
        status_ = "no matching options - adjust or clear filter (Esc)";
        return;
    }
    if (picker_cursor_ < 0 || picker_cursor_ >= static_cast<int>(picker_rows_.size())) {
        page_ = Page::Items;
        return;
    }
    const std::string selected = picker_rows_[picker_cursor_].value;
    if (picker_kind_ == PickerKind::ApiKey) {
        editor_key_ = selected;
        editor_draft_.clear();
        editor_cursor_ = 0;
        editor_error_.clear();
        editor_masked_ = true;
        editor_mode_ = EditorMode::SecretKey;
        page_ = Page::Editor;
        status_ = "paste/type " + selected +
                  " (Enter saves to secrets.env 0600; empty Enter clears; Esc cancels)";
        return;
    }
    if (picker_kind_ == PickerKind::CleanupPrompt) {
        if (selected == kPromptAddNew) {
            pending_prompt_name_.clear();
            editing_prompt_id_.clear();
            editor_key_ = "New prompt name (optional)";
            editor_draft_.clear();
            editor_cursor_ = 0;
            editor_error_.clear();
            editor_masked_ = false;
            editor_mode_ = EditorMode::PromptName;
            page_ = Page::Editor;
            status_ = "enter a name for the custom prompt (Enter continues, Esc cancels)";
            return;
        }
        std::string err;
        if (!lwf::prompts::SetActivePrompt(prompt_store_, selected, err)) {
            status_ = err;
            return;
        }
        if (prompt_saver_) {
            std::string save_err;
            if (!prompt_saver_(prompt_store_, save_err)) {
                status_ = save_err.empty() ? "failed to save cleanup_prompts.json" : save_err;
                return;
            }
        }
        OpenCleanupPromptPicker();
        status_ = "cleanup prompt set to '" + lwf::prompts::ActivePromptName(prompt_store_) +
                  "' (applied live)";
        return;
    }
    if (picker_kind_ == PickerKind::Language) {
        if (selected == kLanguageCustom) {
            SwitchLanguagePickerToTextEditor();
            return;
        }
        store_.SetString(picker_key_, selected);
        dirty_ = true;
        MarkKeyDirty(picker_key_);
        status_ = picker_key_ + " set to " + selected + " (save + restart daemon to apply)";
        RefreshItemRows();
        page_ = Page::Items;
        return;
    }
    if (picker_kind_ == PickerKind::SttProvider) {
        store_.SetString("stt_provider", selected);
        dirty_ = true;
        MarkKeyDirty("stt_provider");
        if (selected == "local") {
            status_ = "stt_provider set to local (on-device; save + restart daemon to apply)";
        } else {
            const char* env_name = ApiKeyEnvFor(selected);
            const bool key_set = IsEnvSet(env_name);
            const bool consent = store_.GetBool("stt_consent_accepted");
            std::string note = "stt_provider set to " + selected;
            if (!consent) {
                note += "; enable stt_consent_accepted";
            }
            if (!key_set && env_name != nullptr && env_name[0] != '\0') {
                note += "; set " + std::string(env_name) + " via API Keys (K)";
            }
            note += " (save + restart daemon to apply)";
            status_ = std::move(note);
        }
        RefreshItemRows();
        page_ = Page::Items;
        return;
    }
    if (picker_kind_ == PickerKind::HotkeyPreset) {
        const std::string key = picker_key_;
        if (selected == kPresetCustom) {
            editor_mode_ = EditorMode::ConfigKey;
            editor_masked_ = false;
            editor_key_ = key;
            editor_draft_ = store_.GetString(key);
            editor_cursor_ = editor_draft_.size();
            editor_error_.clear();
            page_ = Page::Editor;
            status_ = "type the chord (e.g. Ctrl+Shift+F9) - Enter commits, Esc cancels";
            return;
        }
        if (selected == kPresetClear) {
            ClearHotkeyKey(key);
            page_ = Page::Items;
            return;
        }
        if (selected == kPresetDefault) {
            ResetHotkeyKeyToDefault(key);
            page_ = Page::Items;
            return;
        }
        store_.SetString(key, selected);
        dirty_ = true;
        MarkKeyDirty(key);
        status_ = key + " set to " + selected;
        RefreshItemRows();
        page_ = Page::Items;
        return;
    }
    // mic_device is a String schema key - SetString is the same write the
    // free-text editor's CommitEditor performs, so both paths persist
    // identically (and Save + SIGHUP applies it live, #48's daemon wiring).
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

// --- #85 (press-to-capture hotkey) ------------------------------------------

void SettingsMenuModel::SetHotkeyCaptureAvailable(bool available) {
    hotkey_capture_available_ = available;
}

void SettingsMenuModel::OpenHotkeyCapture(const std::string& key) {
    capture_key_ = key;
    capture_chord_.clear();
    capture_error_.clear();
    capture_warnings_.clear();
    capture_has_result_ = false;
    page_ = Page::HotkeyCapture;
    status_ = "press Enter capture, p presets, t/e type, c clear, d default, Esc cancels";
}

void SettingsMenuModel::SetCapturedChord(const std::string& chord) {
    capture_chord_.clear();
    capture_error_.clear();
    capture_warnings_.clear();
    capture_has_result_ = true;

    const auto role = lwf::linuxhotkey::BindingRoleForKey(capture_key_);
    if (!role.has_value()) {
        capture_error_ = "unknown hotkey setting: " + capture_key_;
        status_ = capture_error_;
        return;
    }
    const auto tested = lwf::linuxhotkey::TestChordSupport(chord, *role);
    if (!tested.first) {
        capture_error_ = tested.second;
        status_ = "unsupported chord: " + capture_error_;
        return;
    }
    capture_chord_ = tested.second;
    capture_warnings_ = lwf::linuxhotkey::DetectConflicts(capture_chord_, *role, store_);
    if (capture_warnings_.empty()) {
        status_ = "captured " + capture_chord_ + " (no conflicts) - Enter applies, Esc cancels";
    } else {
        status_ = "captured " + capture_chord_ + " with " +
                  std::to_string(capture_warnings_.size()) +
                  " warning(s) - Enter applies, Esc cancels";
    }
}

void SettingsMenuModel::SetCaptureCancelled(const std::string& reason) {
    capture_chord_.clear();
    capture_error_.clear();
    capture_warnings_.clear();
    capture_has_result_ = false;
    page_ = Page::Items;
    status_ = reason.empty() ? "hotkey capture cancelled" : reason;
}

void SettingsMenuModel::SwitchCaptureToTextEditor() {
    if (page_ != Page::HotkeyCapture) {
        return;
    }
    editor_mode_ = EditorMode::ConfigKey;
    editor_masked_ = false;
    editor_key_ = capture_key_;
    editor_draft_ = store_.GetString(capture_key_);
    capture_chord_.clear();
    capture_error_.clear();
    capture_warnings_.clear();
    capture_has_result_ = false;
    editor_cursor_ = editor_draft_.size();
    editor_error_.clear();
    page_ = Page::Editor;
    status_ = "type the chord (e.g. Ctrl+Shift+F9) - Enter commits, Esc cancels";
}

void SettingsMenuModel::SwitchCaptureToPresets() {
    if (page_ != Page::HotkeyCapture) {
        return;
    }
    const std::string key = capture_key_;
    capture_chord_.clear();
    capture_error_.clear();
    capture_warnings_.clear();
    capture_has_result_ = false;
    OpenHotkeyPresetPicker(key);
}

void SettingsMenuModel::CommitCapturedChord() {
    if (!capture_has_result_ || !capture_error_.empty() || capture_chord_.empty()) {
        if (!capture_error_.empty()) {
            status_ = capture_error_;
        }
        return;
    }
    store_.SetString(capture_key_, capture_chord_);
    dirty_ = true;
    MarkKeyDirty(capture_key_);
    status_ = capture_key_ + " set to " + capture_chord_;
    capture_chord_.clear();
    capture_error_.clear();
    capture_warnings_.clear();
    capture_has_result_ = false;
    RefreshItemRows();
    page_ = Page::Items;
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
        if (row.label == "API Keys") {
            OpenApiKeyPicker();
            return;
        }
        // Issue #81 + Wayland fallback: use daemon learn mode when X11 or
        // evdev is active; otherwise fall back cleanly to TUI interactive
        // capture or the curated preset picker for hotkey_ptt.
        if (!daemon_learn_available_) {
            if (hotkey_capture_available_) {
                OpenHotkeyCapture("hotkey_ptt");
            } else {
                OpenHotkeyPresetPicker("hotkey_ptt");
            }
            return;
        }
        BeginHotkeyCapture();
        return;
    }
    if (row.type == SettingsStore::Type::Bool) {
        ToggleBool(row);
        return;
    }
    if (row.key == "whisper_language") {
        OpenLanguagePicker("whisper_language", "local");
        return;
    }
    if (row.key == "stt_language") {
        OpenLanguagePicker("stt_language",
                           lwf::stt::NormalizeProviderName(store_.GetString("stt_provider")));
        return;
    }
    // A.4: stt_provider uses Page::Picker with env-var presence hints.
    if (row.key == "stt_provider") {
        OpenProviderPicker();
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
    // #85 (press-to-capture hotkey): chord-string hotkey rows open the
    // press-to-capture page when a display backend is available; headless
    // / non-X11 builds fall back honestly to the free-text editor.
    if (lwf::linuxhotkey::IsCaptureHotkeyKey(row.key)) {
        if (hotkey_capture_available_) {
            OpenHotkeyCapture(row.key);
            return;
        }
        status_ = "no display backend for hotkey capture - type the chord (or press p for presets)";
    }
    editor_mode_ = EditorMode::ConfigKey;
    editor_masked_ = false;
    editor_key_ = row.key;
    editor_draft_ = row.value;
    editor_cursor_ = editor_draft_.size();
    editor_error_.clear();
    page_ = Page::Editor;
}

void SettingsMenuModel::SetEditorText(const std::string& text) {
    editor_draft_ = text;
    editor_cursor_ = editor_draft_.size();
    editor_error_.clear();
}

void SettingsMenuModel::EditorInsertByte(char byte) {
    if (editor_cursor_ > editor_draft_.size()) {
        editor_cursor_ = editor_draft_.size();
    }
    editor_draft_.insert(editor_cursor_, 1, byte);
    ++editor_cursor_;
    editor_error_.clear();
}

bool SettingsMenuModel::EditorBackspaceChar() {
    if (editor_cursor_ > editor_draft_.size()) {
        editor_cursor_ = editor_draft_.size();
    }
    if (editor_cursor_ == 0 || editor_draft_.empty()) {
        return false;
    }
    // Remove one UTF-8 character before editor_cursor_: back up over
    // continuation bytes (10xxxxxx) to the lead byte, then erase [pos, cursor).
    std::size_t pos = editor_cursor_ - 1;
    while (pos > 0 && (static_cast<unsigned char>(editor_draft_[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    editor_draft_.erase(pos, editor_cursor_ - pos);
    editor_cursor_ = pos;
    editor_error_.clear();
    return true;
}

bool SettingsMenuModel::EditorMoveLeft() {
    if (editor_cursor_ > editor_draft_.size()) {
        editor_cursor_ = editor_draft_.size();
    }
    if (editor_cursor_ == 0) {
        return false;
    }
    std::size_t pos = editor_cursor_ - 1;
    while (pos > 0 && (static_cast<unsigned char>(editor_draft_[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    editor_cursor_ = pos;
    return true;
}

bool SettingsMenuModel::EditorMoveRight() {
    if (editor_cursor_ >= editor_draft_.size()) {
        editor_cursor_ = editor_draft_.size();
        return false;
    }
    std::size_t pos = editor_cursor_ + 1;
    while (pos < editor_draft_.size() &&
           (static_cast<unsigned char>(editor_draft_[pos]) & 0xC0) == 0x80) {
        ++pos;
    }
    editor_cursor_ = pos;
    return true;
}

void SettingsMenuModel::EditorMoveHome() {
    editor_cursor_ = 0;
}

void SettingsMenuModel::EditorMoveEnd() {
    editor_cursor_ = editor_draft_.size();
}

bool SettingsMenuModel::EditorDeleteChar() {
    if (editor_cursor_ >= editor_draft_.size()) {
        return false;
    }
    std::size_t end = editor_cursor_ + 1;
    while (end < editor_draft_.size() &&
           (static_cast<unsigned char>(editor_draft_[end]) & 0xC0) == 0x80) {
        ++end;
    }
    editor_draft_.erase(editor_cursor_, end - editor_cursor_);
    editor_error_.clear();
    return true;
}

bool SettingsMenuModel::EditorClearLine() {
    if (editor_draft_.empty()) {
        return false;
    }
    editor_draft_.clear();
    editor_cursor_ = 0;
    editor_error_.clear();
    return true;
}

bool SettingsMenuModel::EditorDeleteWord() {
    if (editor_cursor_ > editor_draft_.size()) {
        editor_cursor_ = editor_draft_.size();
    }
    if (editor_cursor_ == 0) {
        return false;
    }
    std::size_t pos = editor_cursor_;
    while (pos > 0 && (editor_draft_[pos - 1] == ' ' || editor_draft_[pos - 1] == '\t')) {
        --pos;
    }
    while (pos > 0 && editor_draft_[pos - 1] != ' ' && editor_draft_[pos - 1] != '\t') {
        --pos;
    }
    while (pos > 0 && (static_cast<unsigned char>(editor_draft_[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    editor_draft_.erase(pos, editor_cursor_ - pos);
    editor_cursor_ = pos;
    editor_error_.clear();
    return true;
}

bool SettingsMenuModel::EditorKillToEnd() {
    if (editor_cursor_ >= editor_draft_.size()) {
        return false;
    }
    editor_draft_.erase(editor_cursor_);
    editor_error_.clear();
    return true;
}

std::optional<std::string> SettingsMenuModel::CommitEditor() {
    auto fail = [this](std::string msg) -> std::optional<std::string> {
        editor_error_ = msg;
        return msg;
    };
    editor_error_.clear();
    if (editor_mode_ == EditorMode::PromptName) {
        pending_prompt_name_ = editor_draft_;
        editor_key_ = "Prompt instructions for '" +
                      (pending_prompt_name_.empty() ? std::string("Custom") : pending_prompt_name_) +
                      "'";
        editor_draft_.clear();
        editor_cursor_ = 0;
        editor_error_.clear();
        editor_mode_ = EditorMode::PromptText;
        status_ = "type cleanup LLM instructions (Enter saves & activates, Esc cancels)";
        return std::nullopt;
    }
    if (editor_mode_ == EditorMode::PromptText) {
        std::string err;
        const std::string id =
            lwf::prompts::AddCustomPrompt(prompt_store_, pending_prompt_name_, editor_draft_, err);
        if (id.empty()) {
            return fail(err);
        }
        if (prompt_saver_) {
            std::string save_err;
            if (!prompt_saver_(prompt_store_, save_err)) {
                return fail(save_err.empty() ? std::string("failed to save cleanup_prompts.json")
                                             : save_err);
            }
        }
        editor_mode_ = EditorMode::ConfigKey;
        editor_draft_.clear();
        pending_prompt_name_.clear();
        OpenCleanupPromptPicker();
        status_ = "added & activated prompt '" + lwf::prompts::ActivePromptName(prompt_store_) +
                  "' (applied live)";
        return std::nullopt;
    }
    if (editor_mode_ == EditorMode::PromptEditText) {
        std::string err;
        if (!lwf::prompts::UpdateCustomPrompt(prompt_store_, editing_prompt_id_, editor_draft_,
                                              err)) {
            return fail(err);
        }
        if (prompt_saver_) {
            std::string save_err;
            if (!prompt_saver_(prompt_store_, save_err)) {
                return fail(save_err.empty() ? std::string("failed to save cleanup_prompts.json")
                                             : save_err);
            }
        }
        editor_mode_ = EditorMode::ConfigKey;
        editor_draft_.clear();
        editing_prompt_id_.clear();
        OpenCleanupPromptPicker();
        status_ = "custom prompt updated (applied live)";
        return std::nullopt;
    }
    if (editor_masked_) {
        editor_mode_ = EditorMode::ConfigKey;
        const std::string env_name = editor_key_;
        const std::string value = editor_draft_;
        editor_draft_.clear();
        editor_masked_ = false;
        if (!secret_saver_) {
            page_ = Page::Items;
            return std::string("secret storage is not wired in this build");
        }
        if (!secret_saver_(env_name, value)) {
            page_ = Page::Items;
            return std::string("failed to save " + env_name + " to secrets.env");
        }
        if (value.empty()) {
            status_ = env_name + " cleared from secrets.env (F5/R restarts daemon)";
        } else {
            status_ = env_name + " saved to secrets.env (0600, config.json untouched; F5/R restarts daemon)";
        }
        OpenApiKeyPicker();
        return std::nullopt;
    }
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
                    return fail("invalid value for " + std::string(entry->key));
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
                    return fail("invalid value for " + std::string(entry->key));
                }
                // R09-1: stod happily parses "nan"/"inf" and
                // std::clamp(NaN) is NaN - SetNumber's range guard misses
                // it, config.json gets a JSON null, and the next load
                // silently reverts to the default. Non-finite input is an
                // invalid value, same as unparsable text (draft untouched).
                if (!std::isfinite(parsed)) {
                    return fail("invalid value for " + std::string(entry->key));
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
        return fail("invalid value for " + std::string(entry->key));
    }
    dirty_ = true;
    MarkKeyDirty(entry->key);
    RefreshItemRows();
    page_ = Page::Items;
    return std::nullopt;
}

std::string SettingsMenuModel::Apply(Action action) {
    if (action != Action::QuitDaemon) {
        quit_daemon_armed_ = false;
    }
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
    // A capture result (Learned/Failed) stays on the status line until the
    // next action, whatever it is; the action may start a new capture.
    if (learn_state_ == LearnState::Learned || learn_state_ == LearnState::Failed) {
        SetLearnState(LearnState::Idle, std::string());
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
            } else if (page_ == Page::HotkeyCapture) {
                CommitCapturedChord();
            }
            break;
        case Action::Back:
            if (page_ == Page::Items) {
                page_ = Page::Groups;
                status_.clear();
            } else if (page_ == Page::Editor) {
                const bool was_secret = editor_masked_;
                const bool was_prompt = (editor_mode_ == EditorMode::PromptName ||
                                         editor_mode_ == EditorMode::PromptText ||
                                         editor_mode_ == EditorMode::PromptEditText);
                editor_draft_.clear();
                editor_masked_ = false;
                editor_mode_ = EditorMode::ConfigKey;
                pending_prompt_name_.clear();
                editing_prompt_id_.clear();
                if (was_secret) {
                    OpenApiKeyPicker();
                    status_ = "API key edit cancelled";
                } else if (was_prompt) {
                    OpenCleanupPromptPicker();
                    status_ = "prompt edit cancelled";
                } else {
                    page_ = Page::Items;
                    status_ = "edit cancelled";
                }
            } else if (page_ == Page::Picker) {
                page_ = Page::Items;
                if (picker_kind_ == PickerKind::SttProvider) {
                    status_ = "provider pick cancelled";
                } else if (picker_kind_ == PickerKind::HotkeyPreset) {
                    status_ = "preset pick cancelled";
                } else if (picker_kind_ == PickerKind::ApiKey) {
                    status_ = "API key manager closed";
                } else if (picker_kind_ == PickerKind::CleanupPrompt) {
                    status_ = "cleanup prompt picker closed";
                } else if (picker_kind_ == PickerKind::Language) {
                    status_ = "language pick cancelled";
                } else {
                    status_ = "mic pick cancelled";
                }
            } else if (page_ == Page::HotkeyCapture) {
                SetCaptureCancelled("hotkey capture cancelled");
            } else if (page_ == Page::ConfirmRestart) {
                return CancelConfirmRestart();
            }
            break;
        case Action::OpenPresets:
            if (page_ == Page::Items && item_cursor_ >= 0 &&
                item_cursor_ < static_cast<int>(item_rows_.size())) {
                const ItemRow& row = item_rows_[item_cursor_];
                if (!row.is_action && lwf::linuxhotkey::IsCaptureHotkeyKey(row.key)) {
                    OpenHotkeyPresetPicker(row.key);
                }
            } else if (page_ == Page::HotkeyCapture) {
                SwitchCaptureToPresets();
            }
            break;
        case Action::ClearBinding:
            if (page_ == Page::Items && item_cursor_ >= 0 &&
                item_cursor_ < static_cast<int>(item_rows_.size())) {
                const ItemRow& row = item_rows_[item_cursor_];
                if (!row.is_action && lwf::linuxhotkey::IsCaptureHotkeyKey(row.key)) {
                    ClearHotkeyKey(row.key);
                }
            } else if (page_ == Page::HotkeyCapture) {
                const std::string key = capture_key_;
                capture_chord_.clear();
                capture_error_.clear();
                capture_warnings_.clear();
                capture_has_result_ = false;
                ClearHotkeyKey(key);
                page_ = Page::Items;
            }
            break;
        case Action::ResetDefault:
            if (page_ == Page::Items && item_cursor_ >= 0 &&
                item_cursor_ < static_cast<int>(item_rows_.size())) {
                const ItemRow& row = item_rows_[item_cursor_];
                if (!row.is_action && lwf::linuxhotkey::IsCaptureHotkeyKey(row.key)) {
                    ResetHotkeyKeyToDefault(row.key);
                }
            } else if (page_ == Page::HotkeyCapture) {
                const std::string key = capture_key_;
                capture_chord_.clear();
                capture_error_.clear();
                capture_warnings_.clear();
                capture_has_result_ = false;
                ResetHotkeyKeyToDefault(key);
                page_ = Page::Items;
            }
            break;
        case Action::OpenApiKeys:
            if (page_ != Page::Groups && page_ != Page::Items && page_ != Page::Picker) {
                return status_;
            }
            OpenApiKeyPicker();
            return status_;
        case Action::OpenCleanupPrompts:
            if (page_ != Page::Groups && page_ != Page::Items && page_ != Page::Picker) {
                return status_;
            }
            OpenCleanupPromptPicker();
            return status_;
        case Action::EditPrompt:
            EditSelectedPrompt();
            return status_;
        case Action::DeletePrompt:
            DeleteSelectedPrompt();
            return status_;
        case Action::OpenLanguagePicker: {
            if (page_ != Page::Groups && page_ != Page::Items && page_ != Page::Picker) {
                return status_;
            }
            const std::string provider =
                lwf::stt::NormalizeProviderName(store_.GetString("stt_provider"));
            const std::string target_key = lwf::stt::LanguageSettingsKeyForProvider(provider);
            for (std::size_t gi = 0; gi < group_names_.size(); ++gi) {
                group_cursor_ = static_cast<int>(gi);
                RefreshItemRows();
                for (std::size_t ii = 0; ii < item_rows_.size(); ++ii) {
                    if (item_rows_[ii].key == target_key) {
                        item_cursor_ = static_cast<int>(ii);
                        OpenLanguagePicker(target_key, provider);
                        return status_;
                    }
                }
            }
            OpenLanguagePicker(target_key, provider);
            return status_;
        }
        case Action::OpenMicPicker:
            if (page_ != Page::Groups && page_ != Page::Items) {
                return status_;
            }
            for (std::size_t gi = 0; gi < group_names_.size(); ++gi) {
                group_cursor_ = static_cast<int>(gi);
                RefreshItemRows();
                for (std::size_t ii = 0; ii < item_rows_.size(); ++ii) {
                    if (item_rows_[ii].key == "mic_device") {
                        item_cursor_ = static_cast<int>(ii);
                        if (!capture_devices_.empty()) {
                            OpenDevicePicker();
                        } else {
                            editor_mode_ = EditorMode::ConfigKey;
                            editor_masked_ = false;
                            editor_key_ = "mic_device";
                            editor_draft_ = store_.GetString("mic_device");
                            editor_cursor_ = editor_draft_.size();
                            editor_error_.clear();
                            page_ = Page::Editor;
                            status_ = "no capture devices detected - type the exact device name";
                        }
                        return status_;
                    }
                }
            }
            return status_;
        case Action::SleepDaemon: {
            if (!sleep_daemon_fn_) {
                status_ = "sleep not available in this session";
                return status_;
            }
            const auto res = sleep_daemon_fn_();
            status_ = res.second.empty()
                          ? (res.first ? "daemon entered sleep mode (models unloaded)"
                                       : "failed to put daemon to sleep")
                          : res.second;
            return status_;
        }
        case Action::QuitDaemon: {
            if (!quit_daemon_fn_) {
                status_ = "daemon quit not available in this session";
                return status_;
            }
            if (!quit_daemon_armed_) {
                quit_daemon_armed_ = true;
                quit_armed_ = false;
                reload_armed_ = false;
                status_ = "press Q again to shut down the daemon, or any other key to cancel";
                return "confirm-quit-daemon";
            }
            quit_daemon_armed_ = false;
            const auto res = quit_daemon_fn_();
            status_ = res.second.empty()
                          ? (res.first ? "daemon shut down" : "failed to shut down daemon")
                          : res.second;
            return status_;
        }
        case Action::RestartDaemon:
            if (page_ != Page::ConfirmRestart) {
                restart_return_page_ = page_;
            }
            if (dirty_) {
                page_ = Page::ConfirmRestart;
                quit_armed_ = false;
                reload_armed_ = false;
                status_ = "unsaved changes: s = save & restart, d = discard & restart, Esc = cancel";
                return "confirm-restart";
            }
            return ExecuteRestart();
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
    constexpr int kCursorCols = 2;   // "> " / ">*" / " *" / "  "
    const int label_cols = (width >= 100) ? 26 : 22;
    constexpr int kMarkerCols = 13;  // "[applies now]"
    const std::string conflict_tag = row.has_conflict ? " [!]" : "";
    const int value_cols = width - kItemPaneX - kCursorCols - label_cols - 1 - 1 - kMarkerCols -
                           static_cast<int>(conflict_tag.size());
    if (value_cols < 1) {
        return std::string();  // below the composed minimum; the TUI's size
                               // gate (kMinCols = 80) already replaced the UI
    }
    std::string label = FitEllipsis(row.label, label_cols);
    std::string value = row.value.empty() ? std::string("(empty)") : row.value;
    value = FitEllipsis(value, value_cols);
    std::string line;
    line.reserve(static_cast<std::size_t>(kCursorCols + label_cols + 1 + value_cols + 1 +
                                          kMarkerCols + static_cast<int>(conflict_tag.size())));
    line += selected ? '>' : ' ';
    line += row.is_dirty ? '*' : ' ';
    line += label;
    if (const int pad = label_cols - static_cast<int>(label.size()); pad > 0) {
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
    line += conflict_tag;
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

std::string SettingsMenuModel::DirtyKeysSummary(std::size_t max_count) const {
    if (dirty_keys_.empty()) {
        return {};
    }
    std::string out;
    std::size_t shown = 0;
    for (const std::string& key : dirty_keys_) {
        if (shown >= max_count) {
            out += " (+" + std::to_string(dirty_keys_.size() - shown) + " more)";
            break;
        }
        if (shown > 0) {
            out += ", ";
        }
        out += key;
        ++shown;
    }
    return out;
}

bool SettingsMenuModel::NeedsRestartForDirtyKeys() const {
    for (const std::string& key : dirty_keys_) {
        if (!LinuxKeyAppliesOnReload(key)) {
            return true;
        }
    }
    return false;
}

std::string SettingsMenuModel::CurrentItemFullValue() const {
    if (page_ != Page::Items || item_cursor_ < 0 ||
        item_cursor_ >= static_cast<int>(item_rows_.size())) {
        return {};
    }
    const ItemRow& row = item_rows_[static_cast<std::size_t>(item_cursor_)];
    if (row.is_action) {
        return {};
    }
    return row.value.empty() ? std::string("(empty)") : row.value;
}

std::string SettingsMenuModel::CurrentItemHint() const {
    if (page_ != Page::Items || item_cursor_ < 0 ||
        item_cursor_ >= static_cast<int>(item_rows_.size())) {
        return {};
    }
    const ItemRow& row = item_rows_[static_cast<std::size_t>(item_cursor_)];
    if (row.has_conflict && !row.conflict_note.empty()) {
        return "CONFLICT: " + row.conflict_note;
    }
    const std::string kh = KeysymHint();
    if (!kh.empty()) {
        return kh;
    }
    if (row.is_action) {
        return "Action: press Enter to run";
    }
    std::string hint = row.key + " = " + (row.value.empty() ? "(empty)" : row.value);
    hint += row.linux_applies_now ? " [applies now]" : " [requires daemon restart]";
    return hint;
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

// --- Issue #81: hotkey capture (daemon learn mode) ---------------------------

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

std::int64_t SettingsMenuModel::ClockNow() const {
    return clock_ ? clock_() : lwf::linuxplatform::SteadyNowMs();
}

std::string SettingsMenuModel::LearnRowValue() const {
    switch (learn_state_) {
        case LearnState::Idle:
            return daemon_learn_available_ ? "press Enter, then the new chord"
                                           : "press Enter to pick preset or capture";
        case LearnState::Waiting:
            return "press the new hotkey now...";
        case LearnState::Learned:
            return "set to " + learn_detail_;
        case LearnState::Failed:
            return "failed: " + learn_detail_;
    }
    return std::string();
}

std::string SettingsMenuModel::LearnStatusLine() const {
    switch (learn_state_) {
        case LearnState::Idle:
            return std::string();
        case LearnState::Waiting:
            // The hold window and the budget are the listener's own
            // constants, so the hint cannot drift from what the daemon does
            // (its session-start log line is rendered from the same values).
            // 75 columns at the current constants: the status line gets
            // width - 1 columns, and at 80 the old 110-column hint lost
            // its end ("auto-cancels after 10 s") to FitEllipsis.
            return "Press the new hotkey (or a modifier held " +
                   FormatLearnDuration(kModifierOnlyHoldMs) +
                   "); Esc cancels; " + FormatLearnDuration(kLearnModeTimeoutMs) + " timeout";
        case LearnState::Learned:
            return "Hotkey set to " + learn_detail_;
        case LearnState::Failed:
            return "Hotkey capture failed: " + learn_detail_;
    }
    return std::string();
}

void SettingsMenuModel::SetLearnState(LearnState state, std::string detail) {
    learn_state_ = state;
    learn_detail_ = std::move(detail);
    RefreshItemRows();
}

void SettingsMenuModel::BeginHotkeyCapture() {
    if (!learn_sender_) {
        SetLearnState(LearnState::Failed, "hotkey capture is not wired in this build");
        return;
    }
    // INVARIANT: Waiting implies a clean model. Every poll re-reads
    // config.json into the store, which would silently discard unsaved
    // edits (and the dirty flags would then lie about them), and nothing
    // can dirty the model while Waiting - Apply swallows every action.
    if (dirty_) {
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
    hotkey_at_begin_ = store_.GetString("hotkey_ptt");
    // Stamped before the send: the daemon stamps the outcome when it
    // processes the request, which is after this on the same clock, and a
    // line stamped before it belongs to an earlier capture.
    learn_sent_at_ms_ = ClockNow();
    // The ack only says the command entered the daemon's queue; the outcome
    // arrives through the status file (or, from an older daemon, through
    // hotkey_ptt changing on disk).
    const std::string refusal = learn_sender_();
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
    const std::string current = store_.GetString("hotkey_ptt");
    if (!current.empty() && current != hotkey_at_begin_) {
        SetLearnState(LearnState::Learned, current);
        return;
    }
    if (ClockNow() >= learn_deadline_ms_) {
        // The daemon writes the chord it captured, so an unchanged
        // hotkey_ptt means none was - except that pressing the CURRENT
        // hotkey again captures it unchanged; say so instead of blaming
        // the user for not pressing anything.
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
