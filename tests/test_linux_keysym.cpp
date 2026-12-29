#include <doctest/doctest.h>
#include "test_env.h"

#include "core/HotkeyBinding.h"
#include "core/SettingsStore.h"
#include "os/LinuxKeysym.h"

#include <cstdio>
#include <filesystem>

using namespace lwf::linuxkeys;

TEST_CASE("keysym to core vk: modifiers map to the Windows VK constants") {
    CHECK(KeysymToCoreVk(XK_Control_L) == kVkCtrl);
    CHECK(KeysymToCoreVk(XK_Control_R) == kVkCtrl);
    CHECK(KeysymToCoreVk(XK_Shift_L) == kVkShift);
    CHECK(KeysymToCoreVk(XK_Shift_R) == kVkShift);
    CHECK(KeysymToCoreVk(XK_Alt_R) == kVkRightAlt);
    CHECK(KeysymToCoreVk(XK_Alt_L) == kVkLeftAlt);
    // AltGr keymaps commonly label the physical Right Alt key as ISO_Level3_Shift.
    CHECK(KeysymToCoreVk(XK_ISO_Level3_Shift) == kVkRightAlt);
    CHECK(IsModifierKeysym(XK_ISO_Level3_Shift));
    CHECK(KeysymToCoreVk(XK_Super_L) == kVkWin);
    CHECK(KeysymToCoreVk(XK_Super_R) == kVkWin);
    CHECK(IsModifierKeysym(XK_Control_L));
    CHECK(IsModifierKeysym(XK_Alt_R));
    CHECK_FALSE(IsModifierKeysym(0x41));
}

TEST_CASE("keysym to core vk: X11 lowercase letters fold to the VK convention") {
    // XLookupKeysym reports XK_a = 0x61; the core chords use 0x41.
    CHECK(KeysymToCoreVk(0x61) == 0x41);
    CHECK(KeysymToCoreVk(0x7A) == 0x5A);
    CHECK(KeysymToCoreVk(0x41) == 0x41);
    // Digits and punctuation pass through, unknown keysyms are dropped.
    CHECK(KeysymToCoreVk(0x30) == 0x30);
    CHECK(KeysymToCoreVk(0x20) == 0x20);
    CHECK(KeysymToCoreVk(0x2C) == 0x2C);
    CHECK(KeysymToCoreVk(0) == 0);
    CHECK(KeysymToCoreVk(0xdeadbeef) == 0);
}

TEST_CASE("keysym to core vk: named keys and function keys") {
    CHECK(KeysymToCoreVk(XK_Escape) == 0x1B);
    CHECK(KeysymToCoreVk(XK_Tab) == 0x09);
    CHECK(KeysymToCoreVk(XK_Insert) == 0x2D);
    CHECK(KeysymToCoreVk(XK_Caps_Lock) == 0x14);
    CHECK(KeysymToCoreVk(XK_Scroll_Lock) == 0x91);
    CHECK(KeysymToCoreVk(XK_Pause) == 0x13);
    CHECK(KeysymToCoreVk(XK_F1) == kVkF1);
    CHECK(KeysymToCoreVk(XK_F1 + 5) == kVkF1 + 5);
    CHECK(KeysymToCoreVk(XK_F1 + 23) == kVkF1 + 23);
}

TEST_CASE("keysym to core vk: VK-colliding ASCII never aliases a named key") {
    // P1-11 (audit M9): the core speaks Windows VK codes, so the ASCII
    // passthrough folded punctuation onto real VK meanings: '-' onto
    // VK_INSERT, '[' onto VK_LWIN (Win), '#$%&'(' onto End/Home/arrows,
    // '.' onto VK_DELETE. A punctuation hotkey silently aliased a different
    // physical key; each colliding keysym now maps to Unknown instead.
    struct Collision {
        std::uint32_t punct;
        std::uint32_t named;  // the named keysym that owns the same byte value
    };
    const Collision collisions[] = {
        {0x23, XK_End},       // '#' vs VK_END
        {0x24, XK_Home},     // '$' vs VK_HOME
        {0x25, 0xff51},      // '%' vs VK_LEFT (XK_Left)
        {0x26, 0xff52},      // '&' vs VK_UP (XK_Up)
        {0x27, 0xff53},      // '\'' vs VK_RIGHT (XK_Right)
        {0x28, 0xff54},     // '(' vs VK_DOWN (XK_Down)
        {0x2D, XK_Insert},   // '-' vs VK_INSERT
        {0x2E, XK_Delete},   // '.' vs VK_DELETE
        {0x5B, XK_Super_L},  // '[' vs VK_LWIN (Win)
    };
    for (const Collision& collision : collisions) {
        CAPTURE(collision.punct);
        CAPTURE(collision.named);
        CHECK(KeysymToCoreVk(collision.punct) == 0);
        CHECK(KeysymToCoreVk(collision.named) != 0);
        CHECK(KeysymToCoreVk(collision.punct) != KeysymToCoreVk(collision.named));
    }
    // '\' and ']' collide with VK_RWIN/VK_APPS, keys no X11 keysym in the
    // vocabulary owns; they still must not pass through as ASCII.
    CHECK(KeysymToCoreVk(0x5C) == 0);
    CHECK(KeysymToCoreVk(0x5D) == 0);
    // The named keys keep their VK byte values.
    CHECK(KeysymToCoreVk(XK_End) == 0x23);
    CHECK(KeysymToCoreVk(XK_Home) == 0x24);
    CHECK(KeysymToCoreVk(XK_Insert) == 0x2D);
    CHECK(KeysymToCoreVk(XK_Delete) == 0x2E);
    CHECK(KeysymToCoreVk(XK_Super_L) == kVkWin);
    // Non-colliding punctuation still passes through.
    CHECK(KeysymToCoreVk(0x2C) == 0x2C);
    CHECK(KeysymToCoreVk(0x30) == 0x30);
    CHECK(KeysymToCoreVk(0x5F) == 0x5F);
    // Inverse-table consistency for the excluded codes (mirrors
    // kVkCollidingAsciiCodes in LinuxKeysym.h): a real VK decodes back
    // through its NAMED keysym (never through the ASCII byte), and the VKs
    // no key owns (RWIN/APPS) map to 0 like every unknown VK.
    const std::uint32_t colliding_codes[] = {0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
                                             0x2D, 0x2E, 0x5B, 0x5C, 0x5D};
    for (const std::uint32_t code : colliding_codes) {
        CAPTURE(code);
        const std::uint32_t keysym = CoreVkToKeysym(code);
        if (keysym != 0) {
            CHECK(keysym != code);  // named keysym, not the ASCII passthrough
            CHECK(KeysymToCoreVk(keysym) == code);
        }
    }
    CHECK(CoreVkToKeysym(0x5C) == 0);
    CHECK(CoreVkToKeysym(0x5D) == 0);
}

TEST_CASE("core vk to keysym round trips for the tracker-relevant set") {
    const std::uint32_t vks[] = {kVkCtrl, kVkShift, kVkAlt, kVkWin, 0x1B, 0x09, 0x2D};
    for (const std::uint32_t vk : vks) {
        const std::uint32_t keysym = CoreVkToKeysym(vk);
        REQUIRE(keysym != 0);
        if (vk == kVkAlt) {
            // Generic Alt maps to a concrete side; both sides must decode
            // back to a code the tracker treats as Alt.
            CHECK(KeysymToCoreVk(keysym) == kVkLeftAlt);
        } else {
            CHECK(KeysymToCoreVk(keysym) == vk);
        }
    }
}

// Issue #85 (found while rendering captured chords): the forward table maps
// XK_F1..XK_F24 to the Windows F-key VKs 0x70..0x87, which are NOT their
// X11 keysyms (0xffbe..) - 0x74 is the letter 't'. The inverse used to hand
// the VK back as the keysym, so PlanX11Grabs asked the server for the
// keycode of that letter: a chord captured as F8 was planned as plain 'w'
// (swallowed system-wide) and never fired. The inverse must be the exact
// reverse of the forward table.
TEST_CASE("core vk to keysym: F-key VKs are their X11 keysyms, not letters (#85)") {
    for (std::uint32_t index = 0; index < 24; ++index) {
        const std::uint32_t vk = kVkF1 + index;
        CAPTURE(index);
        CHECK(CoreVkToKeysym(vk) == XK_F1 + index);
        CHECK(KeysymToCoreVk(CoreVkToKeysym(vk)) == vk);
        CHECK(KeysymDisplayName(CoreVkToKeysym(vk)) == "F" + std::to_string(index + 1));
    }
    // The letters those bytes would otherwise name stay letters.
    CHECK(KeysymDisplayName(CoreVkToKeysym(0x74)) != "t");
    CHECK(KeysymDisplayName(CoreVkToKeysym(0x77)) != "w");
    CHECK(CoreVkToKeysym(0x88) == 0);  // one past F24: unknown
}

TEST_CASE("keysym display and parse are inverse for named keys") {
    for (const std::uint32_t keysym :
         {XK_Control_L, XK_Shift_L, XK_Alt_R, XK_Super_L, XK_Escape, XK_Tab, XK_Insert,
          XK_Caps_Lock, XK_Scroll_Lock, XK_Pause, XK_Return, XK_Delete, XK_F1,
          XK_F1 + 11}) {
        const std::string name = KeysymDisplayName(keysym);
        CAPTURE(name);
        const auto parsed = ParseKeysymName(name);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == keysym);
    }
    CHECK(*ParseKeysymName("f") == 0x46);  // single letters are key names
    CHECK(ParseKeysymName("D") == 0x44);
    CHECK(ParseKeysymName("f10") == XK_F1 + 9);
    CHECK(ParseKeysymName("f24") == XK_F1 + 23);
    CHECK_FALSE(ParseKeysymName("f25").has_value());
    // W04-5 (post-fix review): the f<number> branch must never throw - a
    // digit run that overflows int is nullopt like every other unparsed
    // name (contract: "nullopt when not understood").
    CHECK_FALSE(ParseKeysymName("f999999999999999999999").has_value());
    CHECK_FALSE(ParseKeysymName("nonsense").has_value());
    CHECK(ParseKeysymName("0xffe9") == XK_Alt_L);
    CHECK_FALSE(ParseKeysymName("").has_value());
}

TEST_CASE("evdev maps every US letter and digit to its actual key") {
    struct Mapping {
        std::uint16_t code;
        std::uint32_t keysym;
    };
    const Mapping mappings[] = {
        {KEY_1, 0x31}, {KEY_2, 0x32}, {KEY_3, 0x33}, {KEY_4, 0x34}, {KEY_5, 0x35},
        {KEY_6, 0x36}, {KEY_7, 0x37}, {KEY_8, 0x38}, {KEY_9, 0x39}, {KEY_0, 0x30},
        {KEY_Q, 0x51}, {KEY_W, 0x57}, {KEY_E, 0x45}, {KEY_R, 0x52}, {KEY_T, 0x54},
        {KEY_Y, 0x59}, {KEY_U, 0x55}, {KEY_I, 0x49}, {KEY_O, 0x4F}, {KEY_P, 0x50},
        {KEY_A, 0x41}, {KEY_S, 0x53}, {KEY_D, 0x44}, {KEY_F, 0x46}, {KEY_G, 0x47},
        {KEY_H, 0x48}, {KEY_J, 0x4A}, {KEY_K, 0x4B}, {KEY_L, 0x4C},
        {KEY_Z, 0x5A}, {KEY_X, 0x58}, {KEY_C, 0x43}, {KEY_V, 0x56},
        {KEY_B, 0x42}, {KEY_N, 0x4E}, {KEY_M, 0x4D},
    };

    for (const Mapping& mapping : mappings) {
        CAPTURE(mapping.code);
        CAPTURE(mapping.keysym);
        CHECK(EvdevCodeToKeysym(mapping.code) == mapping.keysym);
        CHECK(KeysymToCoreVk(EvdevCodeToKeysym(mapping.code)) == mapping.keysym);
    }
    CHECK(EvdevCodeToKeysym(KEY_BACKSPACE) == XK_BackSpace);
    CHECK(KeysymToCoreVk(EvdevCodeToKeysym(KEY_BACKSPACE)) == 0x08);
}

TEST_CASE("evdev mapping covers the advertised codes and hits core VKs") {
    const std::vector<std::uint16_t> codes = KnownEvdevCodes();
    REQUIRE_FALSE(codes.empty());
    for (const std::uint16_t code : codes) {
        CAPTURE(code);
        const std::uint32_t keysym = EvdevCodeToKeysym(code);
        CHECK(keysym != 0);
        CHECK(KeysymToCoreVk(keysym) != 0);
    }
    // Spot checks against the frozen input-event-codes.h ABI.
    CHECK(EvdevCodeToKeysym(KEY_LEFTCTRL) == XK_Control_L);
    CHECK(EvdevCodeToKeysym(KEY_RIGHTALT) == XK_Alt_R);
    CHECK(EvdevCodeToKeysym(KEY_A) == 0x41);
    CHECK(EvdevCodeToKeysym(KEY_SPACE) == 0x20);
    CHECK(EvdevCodeToKeysym(KEY_F1) == XK_F1);
    CHECK(EvdevCodeToKeysym(88) == XK_F1 + 11);  // KEY_F12
    CHECK(EvdevCodeToKeysym(0) == 0);
    CHECK(EvdevCodeToKeysym(999) == 0);
}

namespace {
SettingsStore StoreForFile(const std::string& path) {
    return SettingsStore(path);
}
}  // namespace

TEST_CASE("the additive hotkey_keysym key loads with its default") {
    const std::string path = lwf_test::TempPath("lwf-test-keysym-schema.json");
    std::remove(path.c_str());
    SettingsStore store = StoreForFile(path);
    CHECK(store.HasKey("hotkey_keysym"));
    CHECK(store.GetInt("hotkey_keysym") == 0);
    CHECK(store.GetBool("hotkey_evdev_enabled") == false);
    CHECK(store.GetBool("daemon_toasts") == true);
    // Additive: the Windows legacy key keeps its VK semantics untouched.
    CHECK(store.GetInt("hotkey_code") == 165);
    std::remove(path.c_str());
}
