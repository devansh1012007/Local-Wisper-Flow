// Press-to-capture hotkey seam tests (Issue #85): chord capture state machine,
// canonical formatting, validation/support check, conflict detection (existing
// bindings, AltGr, desktop shortcuts), Escape/timeout cancellation, and
// headless fallback.

#include "os/LinuxHotkeyCapture.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

std::string TempSettingsPath(const char* tag) {
    return std::string(lwf_test::TempPath("lwf-test-capture-")) + tag + ".json";
}

}  // namespace

TEST_CASE("format captured chord canonicalizes, deduplicates, and drops zero") {
    CHECK(lwf::linuxhotkey::FormatCapturedChord({}) == "");
    CHECK(lwf::linuxhotkey::FormatCapturedChord({0, 0}) == "");
    CHECK(lwf::linuxhotkey::FormatCapturedChord({HotkeyBinding::kRightAlt}) == "Rightalt");
    CHECK(lwf::linuxhotkey::FormatCapturedChord(
              {HotkeyBinding::kF1 + 8, HotkeyBinding::kShift, HotkeyBinding::kCtrl,
               HotkeyBinding::kCtrl, 0}) == "Ctrl+F9+Shift");
    CHECK(lwf::linuxhotkey::FormatCapturedChord({HotkeyBinding::kWin, HotkeyBinding::kCtrl}) ==
          "Ctrl+Win");
}

TEST_CASE("chord capture state: modifier + key chord captures on non-modifier press") {
    lwf::linuxhotkey::ChordCaptureState state(10'000);

    // Hold Ctrl, then Shift: still waiting.
    CHECK_FALSE(state.OnKeyEvent(true, HotkeyBinding::kCtrl, true, false, {}, 100).has_value());
    CHECK_FALSE(state.OnKeyEvent(true, HotkeyBinding::kShift, true, false,
                                 {HotkeyBinding::kCtrl}, 150)
                    .has_value());

    // Press F9: captures Ctrl+F9+Shift.
    const auto result = state.OnKeyEvent(true, HotkeyBinding::kF1 + 8, false, false,
                                         {HotkeyBinding::kCtrl, HotkeyBinding::kShift}, 200);
    REQUIRE(result.has_value());
    CHECK(result->status == lwf::linuxhotkey::CaptureStatus::Captured);
    CHECK(result->binding == "Ctrl+F9+Shift");
    REQUIRE(result->keys.size() == 3);
}

TEST_CASE("chord capture state: modifier + key strips generic Alt when side Alt is held") {
    lwf::linuxhotkey::ChordCaptureState state(10'000);
    CHECK_FALSE(
        state.OnKeyEvent(true, HotkeyBinding::kRightAlt, true, false, {}, 100).has_value());
    const auto result = state.OnKeyEvent(true, HotkeyBinding::kF1 + 8, false, false,
                                         {HotkeyBinding::kAlt, HotkeyBinding::kRightAlt}, 200);
    REQUIRE(result.has_value());
    CHECK(result->status == lwf::linuxhotkey::CaptureStatus::Captured);
    CHECK(result->binding == "F9+Rightalt");
    REQUIRE(result->keys.size() == 2);
}

TEST_CASE("chord capture state: standalone non-modifier key captures immediately") {
    lwf::linuxhotkey::ChordCaptureState state(10'000);
    const auto result =
        state.OnKeyEvent(true, HotkeyBinding::kCapsLock, false, false, {}, 100);
    REQUIRE(result.has_value());
    CHECK(result->status == lwf::linuxhotkey::CaptureStatus::Captured);
    CHECK(result->binding == "Capslock");
}

TEST_CASE("chord capture state: modifier-only single key and chord capture on release") {
    {
        lwf::linuxhotkey::ChordCaptureState state(10'000);
        CHECK_FALSE(
            state.OnKeyEvent(true, HotkeyBinding::kRightAlt, true, false, {}, 100).has_value());
        const auto result =
            state.OnKeyEvent(false, HotkeyBinding::kRightAlt, true, false,
                             {HotkeyBinding::kAlt, HotkeyBinding::kLeftAlt}, 250);
        REQUIRE(result.has_value());
        CHECK(result->status == lwf::linuxhotkey::CaptureStatus::Captured);
        CHECK(result->binding == "Rightalt");
    }
    {
        lwf::linuxhotkey::ChordCaptureState state(10'000);
        CHECK_FALSE(
            state.OnKeyEvent(true, HotkeyBinding::kCtrl, true, false, {}, 100).has_value());
        CHECK_FALSE(state.OnKeyEvent(true, HotkeyBinding::kWin, true, false,
                                     {HotkeyBinding::kCtrl}, 150)
                        .has_value());
        const auto result = state.OnKeyEvent(false, HotkeyBinding::kWin, true, false,
                                             {HotkeyBinding::kCtrl}, 260);
        REQUIRE(result.has_value());
        CHECK(result->status == lwf::linuxhotkey::CaptureStatus::Captured);
        CHECK(result->binding == "Ctrl+Win");
    }
}

TEST_CASE("chord capture state: Escape always cancels and timeout wins over key events") {
    {
        lwf::linuxhotkey::ChordCaptureState state(10'000);
        CHECK_FALSE(
            state.OnKeyEvent(true, HotkeyBinding::kCtrl, true, false, {}, 100).has_value());
        const auto result = state.OnKeyEvent(true, HotkeyBinding::kEscape, false, true,
                                             {HotkeyBinding::kCtrl}, 200);
        REQUIRE(result.has_value());
        CHECK(result->status == lwf::linuxhotkey::CaptureStatus::Cancelled);
        CHECK(result->binding.empty());
    }
    {
        lwf::linuxhotkey::ChordCaptureState state(500);
        const auto result =
            state.OnKeyEvent(true, HotkeyBinding::kCapsLock, false, false, {}, 500);
        REQUIRE(result.has_value());
        CHECK(result->status == lwf::linuxhotkey::CaptureStatus::TimedOut);
        CHECK(result->binding.empty());
    }
    {
        lwf::linuxhotkey::ChordCaptureState state(500);
        CHECK_FALSE(state.Tick(499).has_value());
        const auto result = state.Tick(500);
        REQUIRE(result.has_value());
        CHECK(result->status == lwf::linuxhotkey::CaptureStatus::TimedOut);
    }
}

TEST_CASE("chord capture state: unmapped non-modifier press reports Error") {
    lwf::linuxhotkey::ChordCaptureState state(10'000);
    const auto result = state.OnKeyEvent(true, 0, false, false, {}, 100);
    REQUIRE(result.has_value());
    CHECK(result->status == lwf::linuxhotkey::CaptureStatus::Error);
    CHECK(result->binding.empty());
}

TEST_CASE("test chord support accepts supported chords and rejects invalid ones") {
    const auto ok_combo =
        lwf::linuxhotkey::TestChordSupport("Ctrl+Shift+F9", BindingRole::PushToTalk);
    CHECK(ok_combo.first);
    CHECK(ok_combo.second == "Ctrl+F9+Shift");

    const auto ok_single =
        lwf::linuxhotkey::TestChordSupport("RightAlt", BindingRole::PushToTalk);
    CHECK(ok_single.first);
    CHECK(ok_single.second == "Rightalt");

    const auto bad_empty = lwf::linuxhotkey::TestChordSupport("", BindingRole::PushToTalk);
    CHECK_FALSE(bad_empty.first);

    const auto bad_garbage =
        lwf::linuxhotkey::TestChordSupport("NotAKey+F9", BindingRole::PushToTalk);
    CHECK_FALSE(bad_garbage.first);
}

TEST_CASE("detect conflicts flags existing bindings, AltGr, and desktop shortcuts") {
    const std::string path = TempSettingsPath("conflicts");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("hotkey_ptt", "Ctrl+Win");
    store.SetString("hotkey_handsfree", "Ctrl+Shift+F9");
    store.SetBool("avoid_altgr_conflict", true);

    // Same chord on the SAME role is NOT a conflict.
    CHECK(lwf::linuxhotkey::DetectConflicts("Win+Ctrl", BindingRole::PushToTalk, store).empty());

    // Same chord on a DIFFERENT role (order-insensitive) IS a conflict.
    const auto dup =
        lwf::linuxhotkey::DetectConflicts("Win+Ctrl", BindingRole::CommandMode, store);
    REQUIRE(dup.size() == 1);
    CHECK(dup[0].kind == lwf::linuxhotkey::ConflictKind::ExistingBinding);
    CHECK(dup[0].message.find("PushToTalk") != std::string::npos);

    // RightAlt triggers AltGr warning (stronger copy when avoid_altgr_conflict=true).
    const auto altgr_on =
        lwf::linuxhotkey::DetectConflicts("RightAlt", BindingRole::PushToTalk, store);
    REQUIRE(altgr_on.size() == 1);
    CHECK(altgr_on[0].kind == lwf::linuxhotkey::ConflictKind::AltGr);
    CHECK(altgr_on[0].message.find("avoid_altgr_conflict is enabled") != std::string::npos);

    store.SetBool("avoid_altgr_conflict", false);
    const auto altgr_off =
        lwf::linuxhotkey::DetectConflicts("RightAlt", BindingRole::PushToTalk, store);
    REQUIRE(altgr_off.size() == 1);
    CHECK(altgr_off[0].kind == lwf::linuxhotkey::ConflictKind::AltGr);
    CHECK(altgr_off[0].message.find("non-US keyboard layouts") != std::string::npos);

    // Desktop shortcut warnings (both named and VK hex-encoded letter chords).
    const auto alt_tab =
        lwf::linuxhotkey::DetectConflicts("Alt+Tab", BindingRole::PushToTalk, store);
    REQUIRE(alt_tab.size() == 1);
    CHECK(alt_tab[0].kind == lwf::linuxhotkey::ConflictKind::DesktopShortcut);
    CHECK(alt_tab[0].message.find("Alt+Tab") != std::string::npos);

    const auto ctrl_alt_t =
        lwf::linuxhotkey::DetectConflicts("Ctrl+Alt+0x54", BindingRole::PushToTalk, store);
    REQUIRE(ctrl_alt_t.size() == 1);
    CHECK(ctrl_alt_t[0].kind == lwf::linuxhotkey::ConflictKind::DesktopShortcut);
    CHECK(ctrl_alt_t[0].message.find("Ctrl+Alt+T") != std::string::npos);

    std::remove(path.c_str());
}

TEST_CASE("capture hotkey key mapping identifies the five chord settings") {
    CHECK(lwf::linuxhotkey::IsCaptureHotkeyKey("hotkey_ptt"));
    CHECK(lwf::linuxhotkey::IsCaptureHotkeyKey("hotkey_handsfree"));
    CHECK(lwf::linuxhotkey::IsCaptureHotkeyKey("hotkey_cancel"));
    CHECK(lwf::linuxhotkey::IsCaptureHotkeyKey("hotkey_command"));
    CHECK(lwf::linuxhotkey::IsCaptureHotkeyKey("hotkey_paste_last"));
    CHECK_FALSE(lwf::linuxhotkey::IsCaptureHotkeyKey("hotkey_keysym"));
    CHECK_FALSE(lwf::linuxhotkey::IsCaptureHotkeyKey("mic_device"));
    CHECK(lwf::linuxhotkey::BindingRoleForKey("hotkey_command") == BindingRole::CommandMode);
    CHECK_FALSE(lwf::linuxhotkey::BindingRoleForKey("daemon_toasts").has_value());
}

TEST_CASE("headless test binary reports capture unavailable cleanly") {
    // lwf_tests builds without LWF_HAVE_X11, matching the non-X11 fallback path.
    CHECK_FALSE(lwf::linuxhotkey::CanCaptureChord());
    const auto result = lwf::linuxhotkey::CaptureNextChord(100);
    CHECK(result.status == lwf::linuxhotkey::CaptureStatus::Unavailable);
    CHECK_FALSE(result.message.empty());
}
