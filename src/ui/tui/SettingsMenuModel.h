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
#include "os/LinuxHotkeyRules.h"
#include "os/LinuxLearnStatus.h"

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
        Quit,
    };

    enum class Page { Groups, Items, Editor, Picker, Log, Status, Help };

    struct ItemRow {
        std::string key;        // empty for an action row (it is not a config key)
        std::string label;
        std::string value;
        // Issue #85: what the row SHOWS when that differs from `value` -
        // a chord setting renders its stored text by key names ("Ctrl+K"
        // for "Ctrl+0x4b", hotkey::DisplayChord). Empty = show `value`.
        // `value` itself stays the stored text: the editor starts from it,
        // and the binding parser reads "0x4b", not "K".
        std::string display_value;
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
        // Issue #85: what Enter does on an action row, and the chord key it
        // acts on (empty for None). Capture rides under every chord setting
        // the menu exposes (os/LinuxHotkeyRules.h kChordKeys), Test right
        // after it.
        enum class RowAction { None, Capture, Test };
        RowAction action = RowAction::None;
        std::string action_key;
    };

    // #48 (mic picker): one selectable row of the microphone picker -
    // `value` is what mic_device becomes ("" for the system default, the
    // exact device name otherwise); `label` is what the row shows.
    struct PickerRow {
        std::string label;
        std::string value;
    };

    explicit SettingsMenuModel(SettingsStore& store);

    // --- #48 (mic picker) ------------------------------------------------------
    // The frontend injects the enumerated capture device names (TuiApp:
    // lwf::audio::EnumerateCaptureDevices()). A NON-empty list turns the
    // mic_device row into a selection list (System default + the devices);
    // an EMPTY list - a light build, or no enumeration on this box - is the
    // honest degrade: mic_device keeps the free-text editor. Idempotent;
    // call with fresh data whenever the device set may have changed (the
    // frontend refreshes right before opening the row).
    void SetCaptureDevices(const std::vector<std::string>& devices);

    // True when a picker list is available for mic_device (the frontend
    // uses this to decide which help copy to show).
    bool HasCaptureDevices() const { return !capture_devices_.empty(); }

    // The picker's rows (empty unless page() == Picker). Entry 0 is always
    // the system default (""), the rest mirror the injected list in order.
    const std::vector<PickerRow>& picker_rows() const { return picker_rows_; }

    // Cursor into picker_rows() while page() == Picker.
    int picker_cursor() const { return picker_cursor_; }

    // mic_device value the highlighted picker row would write ("" = system
    // default). Valid while page() == Picker; the meter (TuiApp) opens its
    // preview capture on exactly this name.
    std::string PickerSelectedValue() const;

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
    bool dirty() const { return dirty_; }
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
        Conflict, // issue #85: captured but NOT saved - it shadows another binding
                  // (learn_conflicts()); Enter keeps it, Esc cancels
    };

    // Returns "" when the daemon accepted the learn-hotkey command for chord
    // key `key`, else the user-facing reason it did not
    // (trigger::LearnHotkeyRefusalReason).
    using LearnCommandSender = std::function<std::string(const std::string& key)>;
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

    // Start a capture (Enter on the action row) of the push-to-talk chord.
    // Requires a sender and a CLEAN settings state: the capture re-reads
    // config.json, which would discard unsaved edits - a dirty model answers
    // Failed with that reason and never sends the command. The clean store
    // is re-read from disk first so the capture's baseline is the file the
    // daemon will rewrite, not whatever the TUI last loaded. A refusal from
    // the daemon (not reachable, too old, no X11 backend) is Failed at once.
    // The capture window starts when the send returns, so a slow ack costs
    // no part of it.
    void BeginHotkeyCapture();
    // Issue #85: the same capture for any chord key
    // (os/LinuxHotkeyRules.h kChordKeys); the daemon saves a captured chord
    // under that key.
    void BeginHotkeyCapture(const std::string& key);
    // The chord key of the capture in flight / last capture ("" = none yet).
    const std::string& learn_key() const { return learn_key_; }
    // Call at ~5 Hz while Waiting, AFTER the store was re-read from disk.
    // The daemon's status line for this capture decides: captured is
    // Learned with its label; conflict (issue #85) is Conflict with the
    // bindings it shadows; cancelled / timeout / ended / ignored are Failed
    // with the reason. Without one (older daemon), a changed, non-empty
    // chord value is Learned (even at the deadline) and the deadline
    // without a change is Failed.
    void PollHotkeyCapture();
    // Esc while Waiting: Failed("cancelled"). No-op otherwise.
    void CancelHotkeyCapture();
    // Issue #85, while Conflict: Enter keeps the chord - it is written into
    // the store like a typed edit (dirty; F2 saves it through the normal
    // settings path, which the daemon's reload applies live). Esc cancels:
    // Failed("cancelled"), the previous chord stays. Both are no-ops
    // outside Conflict.
    void KeepConflictingChord();
    void CancelConflictingChord();
    // The other bindings a Conflict chord shadows (ChordConflict).
    const std::vector<lwf::linuxplatform::hotkey::ChordConflict>& learn_conflicts() const {
        return learn_conflicts_;
    }

    LearnState learn_state() const { return learn_state_; }
    // The learned chord (Learned, Conflict) or the reason (Failed); "" otherwise.
    const std::string& learn_detail() const { return learn_detail_; }
    // The status-line text for the active capture state ("" when Idle). The
    // Waiting line carries the seconds left in the daemon's learn budget.
    std::string LearnStatusLine() const;

    // --- Issue #85: test chord --------------------------------------------------
    // "Test Chord" asks the daemon (trigger socket, test-hotkey) whether the
    // chord's grabs are installed and then waits for the user to press it:
    // the daemon's one-shot session reports fired / not seen. The frontend
    // supplies the sender (the daemon's raw one-line reply) and the clock.
    enum class TestState {
        Idle,    // no test in flight
        Testing, // armed: test_detail() is the grab state text
        Fired,   // the chord fired
        NotSeen, // the window passed without the chord
        Failed,  // test_detail() is the reason (daemon too old, unreachable, ...)
    };
    // Sends `test-hotkey <key>` and returns the daemon's reply line.
    using TestCommandSender = std::function<std::string(const std::string& key)>;
    void SetTestCommandSender(TestCommandSender sender);
    // Enter on a "Test Chord" row: arms the daemon's one-shot test for the
    // key's chord. A reply outside the fixed vocabulary (an older daemon's
    // "ok: test-hotkey queued", an error line) is Failed at once.
    void BeginChordTest(const std::string& key);
    // Call at ~5 Hz while Testing: reports the daemon's answer - still
    // waiting (the countdown runs), fired, or not seen once the window
    // passed.
    void PollChordTest();
    // Esc while Testing: back to Idle. The daemon's test is not told: it ends
    // by its own window (os/LinuxHotkeyRules.h ChordTestSession - the chord
    // is no longer consumed and the cancel chord's grab is dropped within
    // kChordTestWindowMs), or at once when a test of another chord starts.
    // No-op otherwise.
    void CancelChordTest();

    TestState test_state() const { return test_state_; }
    const std::string& test_detail() const { return test_detail_; }
    const std::string& test_key() const { return test_key_; }
    // The status-line text for the test state ("" when Idle).
    std::string TestStatusLine() const;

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
    // Removes one UTF-8 CHARACTER (not one byte): continuation bytes are
    // stripped back to the lead byte. False when the draft is empty.
    bool EditorBackspaceChar();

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

    // --- #48 (mic picker) --------------------------------------------------
    // Enter pressed on the mic_device row with a device list available:
    // build picker_rows_ (System default + devices), cursor onto the entry
    // matching the current mic_device (row 0 when unset/unmatched), open
    // Page::Picker.
    void OpenDevicePicker();
    // Picker navigation / selection commit (wired from Apply()).
    void MovePickerCursor(int delta, int page_delta);
    void CommitPickerSelection();

    SettingsStore& store_;
    std::vector<GroupDef> groups_;
    std::vector<std::string> group_names_;
    std::vector<ItemRow> item_rows_;
    int group_cursor_ = 0;
    int item_cursor_ = 0;
    Page page_ = Page::Groups;
    std::string editor_key_;
    std::string editor_draft_;
    bool dirty_ = false;
    std::string status_;
    std::set<std::string> dirty_keys_;
    bool quit_armed_ = false;   // P2-9: unsaved-changes quit confirmation
    bool reload_armed_ = false;  // W06-5: unsaved-changes reload confirmation

    // --- #48 (mic picker) ---------------------------------------------------
    // The injected capture device names (SetCaptureDevices) and the picker
    // state (built by OpenDevicePicker, consumed by the frontend's
    // rendering and the meter's device targeting).
    std::vector<std::string> capture_devices_;
    std::vector<PickerRow> picker_rows_;
    int picker_cursor_ = 0;

    // --- Issue #81 / #85 (hotkey capture and test) ----------------------------
    // The action rows' value text for the current state.
    std::string CaptureRowValue(const std::string& key) const;
    std::string TestRowValue(const std::string& key) const;
    // Set the state and detail, then rebuild the rows (the action rows show
    // the state and Learned refreshes the chord's row from the store).
    void SetLearnState(LearnState state, std::string detail);
    void SetTestState(TestState state, std::string detail);
    std::int64_t ClockNow() const;
    // The daemon's status line for this capture (already stamp-checked):
    // Learned for a captured chord, Conflict when it shadows a binding,
    // Failed with the outcome's reason otherwise.
    void ApplyLearnStatus(const lwf::linuxplatform::LearnStatus& status);
    // Issue #85: apply a parsed test-hotkey reply to the test state.
    void ApplyTestReply(const lwf::linuxplatform::hotkey::TestReply& reply);
    // Runs the action row under the cursor (Capture / Test); false when the
    // row is no action row.
    bool RunRowAction(const ItemRow& row);

    LearnCommandSender learn_sender_;
    LearnStatusReader learn_status_reader_;
    Clock clock_;
    LearnState learn_state_ = LearnState::Idle;
    std::string learn_detail_;
    std::string learn_key_;  // the chord key being captured
    std::vector<lwf::linuxplatform::hotkey::ChordConflict> learn_conflicts_;
    std::string hotkey_at_begin_;  // the captured key's value when the capture started
    // Steady-clock stamp taken just before the learn command was sent; a
    // status line counts only when its stamp is at least this.
    std::int64_t learn_sent_at_ms_ = 0;
    std::int64_t learn_deadline_ms_ = 0;

    TestCommandSender test_sender_;
    TestState test_state_ = TestState::Idle;
    std::string test_detail_;
    std::string test_key_;
    // When the daemon armed the test (its window runs from here) and the
    // TUI's own deadline for a daemon that stops answering (the window plus
    // the poll margin).
    std::int64_t test_armed_at_ms_ = 0;
    std::int64_t test_deadline_ms_ = 0;
};
