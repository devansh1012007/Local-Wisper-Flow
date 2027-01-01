#pragma once

// Settings menu model for the Linux TUI (plan 2026-11-21, change C07).
//
// Pure presentation/navigation state machine over SettingsStore: no ncurses
// types anywhere, so the whole control plane (group/item navigation, value
// editing, validation, clamping, save state) is unit-testable headless. The
// ncurses frontend (TuiApp) only maps keys to Action values and renders the
// model's snapshots.
//
// Editing contract: values are written into the in-memory store immediately
// and marked dirty; the Save action persists atomically (SettingsStore tmp +
// rename) and sends the daemon a SIGHUP so it reloads without a restart.

#include "core/SettingsStore.h"
#include "os/LinuxHotkeyCapture.h"
#include "os/LinuxCleanupPrompts.h"
#include "os/LinuxLearnStatus.h"
#include "stt/cloud/ProviderLanguages.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

class SettingsMenuModel {
public:
    // Frontend intents; TuiApp maps ncurses keys onto these.
    enum class Action {
        Up, Down, PageUp, PageDown,
        Enter,          // open group / begin editing / toggle bool / run an action row
        Back,           // leave group / cancel editor / cancel a waiting capture
        Save,           // persist + reload daemon
        ReloadFromDisk, // discard unsaved edits, re-read config.json
        OpenPresets,    // open role-appropriate hotkey presets picker
        ClearBinding,   // clear/unbind the selected hotkey row
        ResetDefault,   // reset the selected hotkey row to its schema default
        RestartDaemon,  // restart daemon (prompts on unsaved edits)
        SleepDaemon,    // put running daemon to sleep (unload models until next hotkey)
        QuitDaemon,     // shut down the running daemon completely
        OpenMicPicker,  // jump straight to mic_device picker/editor
        OpenLanguagePicker, // open provider-aware language picker + custom input
        OpenApiKeys,        // open TUI API key manager (secrets.env, never config.json)
        OpenCleanupPrompts, // open cleanup LLM prompt modes / custom prompt manager
        EditPrompt,         // edit highlighted custom cleanup prompt
        DeletePrompt,       // delete highlighted custom cleanup prompt
        Quit,
    };

    enum class Page { Groups, Items, Editor, Picker, HotkeyCapture, ConfirmRestart, Log, Status, Help };

    enum class PickerKind { MicDevice, SttProvider, HotkeyPreset, ApiKey, CleanupPrompt, Language };

    struct ItemRow {
        std::string key;        // empty for an action row (it is not a config key)
        std::string label;
        std::string value;
        SettingsStore::Type type = SettingsStore::Type::String;
        bool hot_apply = false;  // schema flag = Linux reload truth (kink 3): true = the daemon's SIGHUP reload applies it live
        // The honest label the TUI shows ("[applies now]" vs "[restart]")
        // comes from the schema's hot_apply flag (single source of truth,
        // matching the main.cpp reload block, P1-5/P1-8).
        bool linux_applies_now = false;
        // Issue #81: a row that DOES something on Enter instead of editing a
        // key (the "Capture Hotkey" row under hotkey_ptt). Never a schema
        // key, so the group-coverage walk skips it and no marker is drawn.
        bool is_action = false;
        // Workstream B: inline conflict indicator when two hotkey roles share
        // the same non-empty binding. Does not alter `value`.
        bool has_conflict = false;
        std::string conflict_note;
        // TUI-08: true when this key has unsaved edits since the last save/reload.
        bool is_dirty = false;
    };

    // #48 (mic picker), A.4 (provider picker), B (hotkey presets): one
    // selectable row of Page::Picker.
    struct PickerRow {
        std::string label;
        std::string value;
        // TUI-07: true for the row matching the currently active setting value.
        bool is_current = false;
    };

    // Sentinel picker values for hotkey presets.
    static constexpr const char* kPresetCustom = "__custom__";
    static constexpr const char* kPresetClear = "__clear__";
    static constexpr const char* kPresetDefault = "__default__";
    static constexpr const char* kPromptAddNew = "__add_prompt__";
    static constexpr const char* kLanguageCustom = "__custom_language__";

    // Injectable env-var presence checker (never returns key values).
    using EnvCheckFn = std::function<bool(const char* name)>;
    // Injectable daemon restart callback: returns {ok, status_message}.
    using RestartFn = std::function<std::pair<bool, std::string>()>;
    // Injectable secret store callbacks (TUI-only API key entry; never touches config.json).
    using SecretReadFn = std::function<std::string(const std::string& env_name)>;
    using SecretSaveFn = std::function<bool(const std::string& env_name, const std::string& value)>;
    // Injectable cleanup prompt store callbacks (persists to cleanup_prompts.json).
    using PromptLoadFn = std::function<lwf::prompts::CleanupPromptStore()>;
    using PromptSaveFn = std::function<bool(const lwf::prompts::CleanupPromptStore&, std::string&)>;
    // Injectable provider-aware language fetcher (queries active cloud provider API or returns local default).
    using LanguageFetchFn = std::function<lwf::stt::ProviderLanguageList(const std::string& provider)>;

    explicit SettingsMenuModel(SettingsStore& store);

    // --- #48 (mic picker) & shared Page::Picker state --------------------------
    // The frontend injects the enumerated capture device names (TuiApp:
    // lwf::audio::EnumerateCaptureDevices()). A NON-empty list turns the
    // mic_device row into a selection list (System default + the devices);
    // an EMPTY list - a light build, or no enumeration on this box - is the
    // honest degrade: mic_device keeps the free-text editor. Idempotent;
    // call with fresh data whenever the device set may have changed (the
    // frontend refreshes right before opening the row).
    void SetCaptureDevices(const std::vector<std::string>& devices);
    // Live refresh while the mic picker is open (hotplugged USB/Bluetooth mics).
    // Rebuilds picker_rows_ keeping the previously highlighted device selected.
    std::string RefreshDevicePicker(const std::vector<std::string>& devices);
    // Switch from the MicDevice picker to the free-text editor for mic_device.
    void SwitchMicPickerToTextEditor();

    // True when a picker list is available for mic_device (the frontend
    // uses this to decide which help copy to show).
    bool HasCaptureDevices() const { return !capture_devices_.empty(); }

    // --- A.4 (cloud STT provider picker) ---------------------------------------
    // Overrides the env-var presence check used to label cloud providers in
    // the stt_provider picker (defaults to std::getenv non-empty check).
    void SetEnvChecker(EnvCheckFn fn);
    void SetSecretCallbacks(SecretReadFn reader, SecretSaveFn saver);
    void SetCleanupPromptCallbacks(PromptLoadFn loader, PromptSaveFn saver);
    void SetLanguageFetchFn(LanguageFetchFn fn);
    std::string RefreshLanguagePicker();
    void SwitchLanguagePickerToTextEditor();
    const std::string& language_picker_provider() const { return language_picker_provider_; }
    const std::string& language_picker_note() const { return language_picker_note_; }
    void SetDaemonLearnAvailable(bool available);
    bool daemon_learn_available() const { return daemon_learn_available_; }
    bool editor_masked() const { return editor_masked_; }
    const std::string& editor_key() const { return editor_key_; }

    // --- B (hotkey presets & quick switching) ----------------------------------
    // Curated role-appropriate presets plus custom/clear/default sentinels.
    static std::vector<PickerRow> HotkeyPresetsForKey(const std::string& key);

    // --- C.5 (daemon restart & unsaved-changes guard) --------------------------
    void SetRestartFn(RestartFn fn);
    void SetSleepDaemonFn(RestartFn fn);
    void SetQuitDaemonFn(RestartFn fn);
    bool HasRestartFn() const { return static_cast<bool>(restart_fn_); }
    // Invokes restart_fn_ directly and returns to the page active before
    // ConfirmRestart (or degrades honestly when unset).
    std::string ExecuteRestart();
    // Called after SaveNow() when the user picked 's' (Save & Restart) on
    // ConfirmRestart.
    std::string ResolveConfirmRestart(bool save_succeeded);
    // Discards dirty tracking and invokes ExecuteRestart() (frontend should
    // reload config.json from disk as well).
    std::string DiscardAndRestart();
    // Leaves ConfirmRestart without restarting or discarding unsaved edits.
    std::string CancelConfirmRestart();

    // What the currently open Page::Picker is choosing.
    PickerKind picker_kind() const { return picker_kind_; }
    const std::string& picker_key() const { return picker_key_; }

    // The picker's rows (empty unless page() == Picker).
    const std::vector<PickerRow>& picker_rows() const { return picker_rows_; }

    // Cursor into picker_rows() while page() == Picker.
    int picker_cursor() const { return picker_cursor_; }

    // TUI-07: live picker search filter (Language / Mic / Provider / Preset pickers).
    const std::string& picker_filter() const { return picker_filter_; }
    const std::vector<int>& picker_visible_indices() const { return picker_filtered_indices_; }
    void SetPickerFilter(const std::string& filter);
    void PickerFilterInsertByte(char byte);
    bool PickerFilterBackspace();
    void ClearPickerFilter();

    // Value the highlighted picker row would write ("" = system default /
    // empty). Valid while page() == Picker; the mic meter (TuiApp) opens its
    // preview capture on this name only when picker_kind() == MicDevice.
    std::string PickerSelectedValue() const;

    // --- #85 (press-to-capture hotkey) ----------------------------------------
    // The frontend injects whether a capture backend is available (TuiApp:
    // lwf::linuxhotkey::CanCaptureChord()). True opens Page::HotkeyCapture
    // for chord-string hotkey rows; false falls back honestly to Page::Editor.
    void SetHotkeyCaptureAvailable(bool available);
    bool HasHotkeyCapture() const { return hotkey_capture_available_; }

    // Records a captured chord, validates support and computes conflicts.
    void SetCapturedChord(const std::string& chord);
    // Cancels capture and returns to Page::Items without touching the store.
    void SetCaptureCancelled(const std::string& reason);
    // Switches from Page::HotkeyCapture to the free-text editor for the same key.
    void SwitchCaptureToTextEditor();
    // Switches from Page::HotkeyCapture to the role-appropriate preset picker.
    void SwitchCaptureToPresets();

    const std::string& capture_key() const { return capture_key_; }
    const std::string& capture_chord() const { return capture_chord_; }
    const std::string& capture_error() const { return capture_error_; }
    const std::vector<lwf::linuxhotkey::ConflictWarning>& capture_warnings() const {
        return capture_warnings_;
    }
    bool capture_has_result() const { return capture_has_result_; }

    // Drives the state machine; returns a short status-line message for the
    // frontend to display ("" when nothing to say).
    std::string Apply(Action action);

    // --- snapshots for rendering ---
    Page page() const { return page_; }
    const std::vector<std::string>& group_names() const { return group_names_; }
    int group_cursor() const { return group_cursor_; }
    const std::vector<ItemRow>& item_rows() const { return item_rows_; }
    int item_cursor() const { return item_cursor_; }
    const std::string& editor_draft() const { return editor_draft_; }
    std::size_t editor_cursor() const { return editor_cursor_; }
    const std::string& editor_error() const { return editor_error_; }
    void ClearEditorError() { editor_error_.clear(); }
    bool dirty() const { return dirty_; }
    const std::set<std::string>& dirty_keys() const { return dirty_keys_; }
    std::size_t dirty_count() const { return dirty_keys_.size(); }
    bool IsKeyDirty(const std::string& key) const { return dirty_keys_.count(key) > 0; }
    std::string DirtyKeysSummary(std::size_t max_count = 4) const;
    bool NeedsRestartForDirtyKeys() const;
    std::string CurrentItemFullValue() const;
    std::string CurrentItemHint() const;
    const std::string& status() const { return status_; }

    // Hint for keysym-valued int keys ("0xffe9 = RightAlt"), "" otherwise.
    std::string KeysymHint() const;

    // --- Issue #81: hotkey capture (daemon learn mode) -----------------------
    // The TUI cannot watch the keyboard - only the daemon owns the X11 grab -
    // so a capture asks the daemon (trigger socket, learn-hotkey) to learn
    // the chord and then polls for the outcome: the daemon's learn.status
    // line when it writes one (every daemon built with #81), else - an older
    // daemon - a changed hotkey_ptt on disk. The model owns the state; the
    // frontend supplies the sender, the status reader and the clock, and
    // re-reads config.json from disk before each poll.
    enum class LearnState {
        Idle,     // no capture in flight
        Waiting,  // the daemon accepted the command; the chord is pending
        Learned,  // a chord was captured: learn_detail() is its label
        Failed,   // learn_detail() is the user-facing reason
    };

    // Returns "" when the daemon accepted the learn-hotkey command, else the
    // user-facing reason it did not (trigger::LearnHotkeyRefusalReason).
    using LearnCommandSender = std::function<std::string()>;
    // Reads <data dir>/learn.status (os/LinuxLearnStatus.h): the daemon's
    // line for the latest learn request, or nullopt when there is none.
    // The model applies it only when its stamp lies within
    // [send, send + kHotkeyCaptureWindowMs] of the waiting capture
    // (IsLearnStatusForCapture): never an outcome a PREVIOUS capture left
    // behind, never a line from before a reboot (the monotonic clock
    // restarts at boot). On Captured the store is reloaded from disk before
    // Learned, so the chord the daemon saved is never overwritten by a
    // stale one on the next save.
    using LearnStatusReader =
        std::function<std::optional<lwf::linuxplatform::LearnStatus>()>;
    // Steady-clock milliseconds (LinuxLearnStatus's SteadyNowMs - the clock
    // the daemon stamps the status file with). The default is the real
    // clock; tests inject a controllable one.
    using Clock = std::function<std::int64_t()>;

    // How long Waiting lasts without an outcome from the daemon - the
    // fallback for a daemon that writes no status file. The daemon's learn
    // session auto-cancels after 10 s (LinuxHotkeyListener's
    // kLearnModeTimeoutMs) and the daemon publishes "ended" at that budget
    // plus kLearnSettleMs; the rest of the margin covers the command queue,
    // the daemon's save and the frontend's ~5 Hz poll.
    // tests/test_tui_model.cpp pins the daemon's "ended" inside the window
    // and the window above the listener's budget.
    static constexpr std::int64_t kHotkeyCaptureWindowMs = 11'000;

    void SetLearnCommandSender(LearnCommandSender sender);
    void SetLearnStatusReader(LearnStatusReader reader);
    void SetClock(Clock clock);

    // Start a capture (Enter on the action row). Requires a sender and a
    // CLEAN settings state: the capture re-reads config.json, which would
    // discard unsaved edits - a dirty model answers Failed with that reason
    // and never sends the command. The clean store is re-read from disk
    // first so the capture's baseline is the file the daemon will rewrite,
    // not whatever the TUI last loaded. A refusal from the daemon (not
    // reachable, too old, no X11 backend) is Failed at once. The capture
    // window starts when the send returns, so a slow ack costs no part of
    // it.
    void BeginHotkeyCapture();
    // Call at ~5 Hz while Waiting, AFTER the store was re-read from disk.
    // The daemon's status line for this capture decides: captured is
    // Learned with its label; cancelled / timeout / ended / ignored are
    // Failed with the reason. Without one (older daemon), a changed,
    // non-empty hotkey_ptt is Learned (even at the deadline) and the
    // deadline without a change is Failed.
    void PollHotkeyCapture();
    // Esc while Waiting: Failed("cancelled"). No-op otherwise.
    void CancelHotkeyCapture();

    LearnState learn_state() const { return learn_state_; }
    // The learned chord (Learned) or the reason (Failed); "" otherwise.
    const std::string& learn_detail() const { return learn_detail_; }
    // The status-line text for the active capture state ("" when Idle).
    std::string LearnStatusLine() const;

    // --- W06-2/W06-4/W06-8 (post-fix wave 2026-12-21): display-fit helpers --
    // Pure text helpers so every ncurses pane truncates identically and the
    // arithmetic is unit-testable headless. Byte budgets are display-safe:
    // a UTF-8 character is never wider than its byte count, so fitting to N
    // bytes always fits N columns (and never splits a character).
    // Truncate the HEAD with a trailing ellipsis (item values, status line).
    static std::string FitEllipsis(const std::string& text, int columns);
    // Truncate the TAIL with a leading ellipsis (the editor draft - keeps
    // the end the user is typing visible).
    static std::string FitEllipsisTail(const std::string& text, int columns);

    // --- W06-2 (post-fix): item-row composition --------------------------------
    // One items-pane row (cursor, label, value, apply-mode marker) that fits
    // `width - kItemPaneX` columns: the value is ellipsized BEFORE the
    // marker so no row ever wraps onto the next line, at 80 (the advertised
    // minimum) and every wider terminal. Empty when narrower than the
    // composed minimum (the TUI's size gate already replaced the UI).
    static constexpr int kItemPaneX = 24;  // left column of the items pane
    static std::string ComposeItemRow(const ItemRow& row, bool selected, int width);

    // --- P2-9 (FR-17, audit L1): UTF-8 editor operations -------------------
    // Appends one raw byte of a (possibly multi-byte) UTF-8 sequence; the
    // frontend feeds ncurses bytes as they arrive.
    void EditorInsertByte(char byte);
    // Removes one UTF-8 CHARACTER before editor_cursor_. False when at start.
    bool EditorBackspaceChar();
    // TUI-06: UTF-8 cursor navigation and editing helpers.
    bool EditorMoveLeft();
    bool EditorMoveRight();
    void EditorMoveHome();
    void EditorMoveEnd();
    bool EditorDeleteChar();
    bool EditorClearLine();
    bool EditorDeleteWord();
    bool EditorKillToEnd();

    // --- P2-9 (FR-16/FR-17, UP-N12): honest save reporting ----------------
    // Reported by the frontend after its persist attempt:
    //   saved=false        -> "save failed; changes still unsaved" + dirty stays
    //   saved + reloaded   -> "saved; daemon reloaded (live keys)" + the
    //                          restart-only list when any changed key needs one
    //   saved + no daemon  -> "saved (no daemon running ...)"
    // Returns the status-line message for the frontend to display.
    std::string MarkSaved(bool saved, bool daemon_reloaded);

    // The restart-only keys among the unsaved edits ("min_hold_ms, ..."),
    // for tests and the E-15 label.
    std::vector<std::string> ChangedRestartOnlyKeys() const;

    // Editing entry points for frontends that already hold text.
    void SetEditorText(const std::string& text);
    std::optional<std::string> CommitEditor();

    // Log viewer tail: reads the last lines of a log file (cross-process,
    // the daemon writes it). Empty when unreadable.
    static std::vector<std::string> TailFile(const std::string& path, std::size_t max_lines);

    // P2-9 (FR-16): the Linux daemon's live reload set - keys the SIGHUP
    // path applies without a restart (bindings via UpdateBindings since
    // P1-8, plus the atomic knobs from P1-5). Everything else is
    // restart-only (see the daemon's "config reloaded" log line).
    static bool LinuxKeyAppliesOnReload(const std::string& key);

private:
    struct GroupDef {
        std::string name;
        std::vector<std::string> keys;
    };

    void BuildGroups();
    void EnterGroup(int index);
    void RefreshItemRows();
    void BeginEdit();
    bool ToggleBool(const ItemRow& row);
    void MoveCursor(int delta, int page_delta);
    void MarkKeyDirty(const std::string& key);

    // --- #48 (mic picker) & shared picker ----------------------------------
    // Enter pressed on the mic_device row with a device list available:
    // build picker_rows_ (System default + devices), cursor onto the entry
    // matching the current mic_device (row 0 when unset/unmatched), open
    // Page::Picker.
    void OpenDevicePicker();
    // A.4: Enter pressed on stt_provider.
    void OpenProviderPicker();
    void OpenLanguagePicker(const std::string& target_key, const std::string& provider);
    // TUI-only API key manager (writes secrets.env with mode 0600, never config.json).
    void OpenApiKeyPicker();
    // B: Open role-appropriate hotkey presets picker.
    void OpenHotkeyPresetPicker(const std::string& key);
    // B: Quick clear / reset-to-default helpers (work from Items or HotkeyCapture).
    void ClearHotkeyKey(const std::string& key);
    void ResetHotkeyKeyToDefault(const std::string& key);
    void AnnotateHotkeyConflicts();
    bool IsEnvSet(const char* name) const;
    // Picker navigation / selection commit (wired from Apply()).
    void RebuildPickerFilter();
    void MovePickerCursor(int delta, int page_delta);
    void CommitPickerSelection();
    void OpenCleanupPromptPicker();
    void EditSelectedPrompt();
    void DeleteSelectedPrompt();

    // --- #85 (press-to-capture hotkey) --------------------------------------
    void OpenHotkeyCapture(const std::string& key);
    void CommitCapturedChord();

    SettingsStore& store_;
    std::vector<GroupDef> groups_;
    std::vector<std::string> group_names_;
    std::vector<ItemRow> item_rows_;
    int group_cursor_ = 0;
    int item_cursor_ = 0;
    Page page_ = Page::Groups;
    Page restart_return_page_ = Page::Groups;
    std::string editor_key_;
    std::string editor_draft_;
    std::size_t editor_cursor_ = 0;
    std::string editor_error_;
    bool dirty_ = false;
    std::string status_;
    std::set<std::string> dirty_keys_;
    bool quit_armed_ = false;         // P2-9: unsaved-changes quit confirmation
    bool reload_armed_ = false;       // W06-5: unsaved-changes reload confirmation
    bool quit_daemon_armed_ = false;  // TUI-03: two-press Q daemon shutdown guard

    // --- #48 (mic picker), A.4 (provider picker), B (hotkey presets) --------
    std::vector<std::string> capture_devices_;
    PickerKind picker_kind_ = PickerKind::MicDevice;
    std::string picker_key_;
    std::vector<PickerRow> picker_rows_;
    std::string picker_filter_;
    std::vector<int> picker_filtered_indices_;
    int picker_cursor_ = 0;
    EnvCheckFn env_checker_;
    SecretReadFn secret_reader_;
    SecretSaveFn secret_saver_;
    enum class EditorMode { ConfigKey, SecretKey, PromptName, PromptText, PromptEditText };
    EditorMode editor_mode_ = EditorMode::ConfigKey;
    bool editor_masked_ = false;
    PromptLoadFn prompt_loader_;
    PromptSaveFn prompt_saver_;
    lwf::prompts::CleanupPromptStore prompt_store_;
    std::string pending_prompt_name_;
    std::string editing_prompt_id_;
    bool daemon_learn_available_ = true;
    RestartFn restart_fn_;
    RestartFn sleep_daemon_fn_;
    RestartFn quit_daemon_fn_;

    // --- #85 (press-to-capture hotkey) --------------------------------------
    bool hotkey_capture_available_ = false;
    std::string capture_key_;
    std::string capture_chord_;
    std::string capture_error_;
    std::vector<lwf::linuxhotkey::ConflictWarning> capture_warnings_;
    bool capture_has_result_ = false;

    // --- Issue #81 (hotkey capture) -------------------------------------------
    // The action row's value text for the current state.
    std::string LearnRowValue() const;
    // Set the state and detail, then rebuild the rows (the action row shows
    // the state and Learned refreshes hotkey_ptt's row from the store).
    void SetLearnState(LearnState state, std::string detail);
    std::int64_t ClockNow() const;
    // The daemon's status line for this capture (already stamp-checked):
    // Learned for a captured chord, Failed with the outcome's reason
    // otherwise.
    void ApplyLearnStatus(const lwf::linuxplatform::LearnStatus& status);

    LearnCommandSender learn_sender_;
    LearnStatusReader learn_status_reader_;
    Clock clock_;
    LearnState learn_state_ = LearnState::Idle;
    std::string learn_detail_;
    std::string hotkey_at_begin_;  // hotkey_ptt when the capture started
    // Steady-clock stamp taken just before the learn command was sent; a
    // status line counts only when its stamp is at least this.
    std::int64_t learn_sent_at_ms_ = 0;
    std::int64_t learn_deadline_ms_ = 0;
    LanguageFetchFn language_fetch_fn_;
    std::string language_picker_provider_;
    std::string language_picker_note_;
};
