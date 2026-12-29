#include "os/LinuxKeysym.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace lwf::linuxkeys {
namespace {

struct KeysymName {
    std::uint32_t keysym;
    const char* name;
};

// Named keys shared between KeysymDisplayName and ParseKeysymName. Kept in a
// single table so the two directions cannot drift apart.
const KeysymName kNamedKeysyms[] = {
    {XK_Control_L, "Ctrl"},  {XK_Control_R, "Ctrl"},   {XK_Shift_L, "Shift"},
    {XK_Shift_R, "Shift"},   {XK_Alt_L, "LeftAlt"},    {XK_Alt_R, "RightAlt"},
    {XK_Super_L, "Win"},     {XK_Super_R, "Win"},      {XK_Escape, "Escape"},
    {XK_Tab, "Tab"},         {XK_Insert, "Insert"},    {XK_Caps_Lock, "CapsLock"},
    {XK_Scroll_Lock, "ScrollLock"}, {XK_Pause, "Pause"}, {XK_Return, "Enter"},
    {XK_BackSpace, "Backspace"}, {XK_Delete, "Delete"}, {XK_Home, "Home"},
    {XK_End, "End"},         {XK_F1, "F1"},
};

struct EvdevEntry {
    std::uint16_t code;
    std::uint32_t keysym;
};

// Evdev KEY_* -> X11 keysym for the modifiers, navigation cluster, function
// keys and the US printable layout. Values follow linux/input-event-codes.h.
const EvdevEntry kEvdevTable[] = {
    {KEY_ESC, XK_Escape},
    {KEY_1, 0x31}, {KEY_2, 0x32}, {KEY_3, 0x33}, {KEY_4, 0x34}, {KEY_5, 0x35},
    {KEY_6, 0x36}, {KEY_7, 0x37}, {KEY_8, 0x38}, {KEY_9, 0x39}, {KEY_0, 0x30},
    {KEY_BACKSPACE, XK_BackSpace}, {KEY_TAB, XK_Tab},
    {KEY_Q, 0x51}, {KEY_W, 0x57}, {KEY_E, 0x45}, {KEY_R, 0x52}, {KEY_T, 0x54},
    {KEY_Y, 0x59}, {KEY_U, 0x55}, {KEY_I, 0x49}, {KEY_O, 0x4F}, {KEY_P, 0x50},
    {KEY_ENTER, XK_Return}, {KEY_LEFTCTRL, XK_Control_L},
    {KEY_A, 0x41}, {KEY_S, 0x53}, {KEY_D, 0x44}, {KEY_F, 0x46}, {KEY_G, 0x47},
    {KEY_H, 0x48}, {KEY_J, 0x4A}, {KEY_K, 0x4B}, {KEY_L, 0x4C},
    {KEY_LEFTSHIFT, XK_Shift_L}, {KEY_LEFTALT, XK_Alt_L},
    {KEY_Z, 0x5A}, {KEY_X, 0x58}, {KEY_C, 0x43}, {KEY_V, 0x56},
    {KEY_B, 0x42}, {KEY_N, 0x4E}, {KEY_M, 0x4D},
    {KEY_RIGHTSHIFT, XK_Shift_R}, {KEY_SPACE, 0x20}, {KEY_CAPSLOCK, XK_Caps_Lock},
    {KEY_SCROLLLOCK, XK_Scroll_Lock}, {KEY_PAUSE, XK_Pause},
    {KEY_RIGHTCTRL, XK_Control_R}, {KEY_RIGHTALT, XK_Alt_R},
    {KEY_HOME, XK_Home}, {KEY_UP, 0xff52}, {KEY_LEFT, 0xff51},
    {KEY_RIGHT, 0xff53}, {KEY_END, XK_End}, {KEY_DOWN, 0xff54},
    {KEY_INSERT, XK_Insert}, {KEY_LEFTMETA, XK_Super_L}, {KEY_RIGHTMETA, XK_Super_R},
};

// F1..F10 are the only contiguous evdev range whose keysyms are also
// contiguous. Printable key rows are intentionally explicit: QWERTY physical
// codes do not follow alphabetical or numeric ASCII order.
struct EvdevRange {
    std::uint16_t first_code;
    std::uint16_t last_code;
    std::uint32_t first_keysym;
};

const EvdevRange kEvdevRanges[] = {
    {59, 68, XK_F1},  // KEY_F1..KEY_F10
};

// The bottom letter row (Z X C V B N M) is not ASCII-contiguous, so it is
// listed in the table above; F11/F12 sit outside the contiguous F-key range.
const EvdevEntry kEvdevExtra[] = {
    {87, XK_F1 + 10},  // KEY_F11
    {88, XK_F1 + 11},  // KEY_F12
    {111, XK_Delete},
};

std::string LowerAscii(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// P1-11 (audit M9): true when this byte value inside 0x20..0x5F is a real
// Windows VK constant (see kVkCollidingAsciiCodes), so it must not be used
// as plain printable ASCII in either direction.
bool CollidesWithVkConstant(std::uint32_t code) {
    for (const std::uint32_t colliding : kVkCollidingAsciiCodes) {
        if (colliding == code) {
            return true;
        }
    }
    return false;
}

}  // namespace

std::uint32_t KeysymToCoreVk(std::uint32_t keysym) {
    switch (keysym) {
        case XK_Control_L:
        case XK_Control_R:
            return kVkCtrl;
        case XK_Shift_L:
        case XK_Shift_R:
            return kVkShift;
        case XK_Alt_R:
        case XK_ISO_Level3_Shift:
            return kVkRightAlt;
        case XK_Super_L:
        case XK_Super_R:
            return kVkWin;
        case XK_Escape:
            return 0x1B;
        case XK_Tab:
            return 0x09;
        case XK_Insert:
            return 0x2D;
        case XK_Caps_Lock:
            return 0x14;
        case XK_Scroll_Lock:
            return 0x91;
        case XK_Pause:
            return 0x13;
        case XK_Return:
            return 0x0D;
        case XK_BackSpace:
            return 0x08;
        case XK_Delete:
            return 0x2E;
        case XK_Home:
            return 0x24;
        case XK_End:
            return 0x23;
        case 0xff52:  // XK_Up
            return 0x26;
        case 0xff54:  // XK_Down
            return 0x28;
        case 0xff51:  // XK_Left
            return 0x25;
        case 0xff53:  // XK_Right
            return 0x27;
        default:
            break;
    }
    // LeftAlt maps to the generic Alt VK so "Alt+X" chords match either
    // physical Alt key (the tracker sees 0xA4 for explicit LeftAlt chords).
    if (keysym == XK_Alt_L) {
        return kVkLeftAlt;
    }
    // Printable ASCII and F1..F24 coincide with the core VK encoding. X11
    // reports letters as lowercase keysyms (XK_a = 0x61); the core uses the
    // Windows VK convention of uppercase, so fold a-z up to A-Z. The
    // VK-colliding values (P1-11) fall through to Unknown: their ASCII
    // meaning would alias a real VK ('-' was Insert, '[' was Win, the
    // arrows were % & ' ( ).
    if (keysym >= 0x20 && keysym <= 0x5F && !CollidesWithVkConstant(keysym)) {
        return keysym;
    }
    if (keysym >= 0x61 && keysym <= 0x7A) {
        return keysym - 0x20;
    }
    if (keysym >= XK_F1 && keysym < XK_F1 + 24) {
        return kVkF1 + (keysym - XK_F1);
    }
    return 0;
}

bool IsModifierKeysym(std::uint32_t keysym) {
    switch (keysym) {
        case XK_Control_L:
        case XK_Control_R:
        case XK_Shift_L:
        case XK_Shift_R:
        case XK_Alt_L:
        case XK_Alt_R:
        case XK_ISO_Level3_Shift:
        case XK_Super_L:
        case XK_Super_R:
            return true;
        default:
            return false;
    }
}

std::uint32_t CoreVkToKeysym(std::uint32_t vk) {
    switch (vk) {
        case kVkCtrl:
            return XK_Control_L;
        case kVkShift:
            return XK_Shift_L;
        case kVkAlt:
        case kVkLeftAlt:
            return XK_Alt_L;
        case kVkRightAlt:
            return XK_Alt_R;
        case kVkWin:
            return XK_Super_L;
        case 0x1B:
            return XK_Escape;
        case 0x09:
            return XK_Tab;
        case 0x2D:
            return XK_Insert;
        case 0x14:
            return XK_Caps_Lock;
        case 0x91:
            return XK_Scroll_Lock;
        case 0x13:
            return XK_Pause;
        case 0x0D:
            return XK_Return;
        case 0x08:
            return XK_BackSpace;
        case 0x2E:
            return XK_Delete;
        case 0x24:
            return XK_Home;
        case 0x23:
            return XK_End;
        case 0x26:
            return 0xff52;  // Up
        case 0x28:
            return 0xff54;  // Down
        case 0x25:
            return 0xff51;  // Left
        case 0x27:
            return 0xff53;  // Right
        default:
            break;
    }
    // P1-11: the colliding codes never fold as ASCII in the inverse
    // direction either. The real VKs among them (End/Home/arrows/Insert/
    // Delete/Win) are handled by the switch above via their named keysym;
    // VK_RWIN/VK_APPS own no key in this vocabulary, so they stay 0 like
    // every unknown VK.
    if (vk >= 0x20 && vk <= 0x5F && !CollidesWithVkConstant(vk)) {
        return vk;
    }
    // The F-key VKs (0x70..0x87, the Windows convention the tracker matches
    // on) are not X11 keysyms: 0x74 is the letter 't'. KeysymToCoreVk maps
    // XK_F1..XK_F24 onto them, so the inverse is that offset - handing the
    // VK back as the keysym made PlanX11Grabs ask for a letter's keycode.
    if (vk >= kVkF1 && vk < kVkF1 + 24) {
        return XK_F1 + (vk - kVkF1);
    }
    return 0;
}

std::string KeysymDisplayName(std::uint32_t keysym) {
    for (const KeysymName& named : kNamedKeysyms) {
        if (named.keysym == keysym) {
            return named.name;
        }
    }
    if (keysym >= XK_F1 && keysym < XK_F1 + 24) {
        return "F" + std::to_string(keysym - XK_F1 + 1);
    }
    if (keysym >= 0x20 && keysym <= 0x7E) {
        const char c = static_cast<char>(keysym);
        return std::string(1, c);
    }
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%x", keysym);
    return buffer;
}

std::optional<std::uint32_t> ParseKeysymName(const std::string& text_in) {
    const std::string text = LowerAscii(text_in);
    if (text.empty()) {
        return std::nullopt;
    }
    for (const KeysymName& named : kNamedKeysyms) {
        if (text == LowerAscii(named.name)) {
            return named.keysym;
        }
    }
    if (text == "control" || text == "lctrl") {
        return XK_Control_L;
    }
    if (text == "lshift") {
        return XK_Shift_L;
    }
    if (text == "rshift") {
        return XK_Shift_R;
    }
    if (text == "rctrl") {
        return XK_Control_R;
    }
    if (text == "lwin" || text == "super" || text == "meta") {
        return XK_Super_L;
    }
    if (text == "esc") {
        return XK_Escape;
    }
    if (text == "return") {
        return XK_Return;
    }
    if (text == "del") {
        return XK_Delete;
    }
    if (text.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(text[0]);
        if (c >= 0x20 && c <= 0x7E) {
            // Uppercase letters and digits are their own keysyms; lowercase
            // letters map to the uppercase keysym like the Windows binding
            // parser does.
            if (c >= 'a' && c <= 'z') {
                return static_cast<std::uint32_t>(c - 'a' + 'A');
            }
            return static_cast<std::uint32_t>(c);
        }
        return std::nullopt;
    }
    if (text.size() >= 2 && text[0] == 'f' &&
        text.find_first_not_of("0123456789", 1) == std::string::npos) {
        // W04-5 (post-fix review): std::stoi throws std::out_of_range for a
        // digit run that overflows int ("f999999999999999999999"); the
        // documented contract ("nullopt when not understood") and the 0x
        // branch below both promise a return instead of an exception. Wrap
        // it like the 0x branch so a user-pasted F-key name can never crash
        // a future caller (the TUI hotkey editor seam this parser is for).
        try {
            const int index = std::stoi(text.substr(1));
            if (index >= 1 && index <= 24) {
                return XK_F1 + static_cast<std::uint32_t>(index - 1);
            }
        } catch (const std::exception&) {
            // out_of_range (overflowed int): not an F-key
        }
        return std::nullopt;
    }
    if (text.rfind("0x", 0) == 0) {
        try {
            const unsigned long value = std::stoul(text, nullptr, 16);
            if (value <= 0xFFFFFFFFUL) {
                return static_cast<std::uint32_t>(value);
            }
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::uint32_t EvdevCodeToKeysym(std::uint16_t code) {
    for (const EvdevEntry& entry : kEvdevExtra) {
        if (entry.code == code) {
            return entry.keysym;
        }
    }
    for (const EvdevEntry& entry : kEvdevTable) {
        if (entry.code == code) {
            return entry.keysym;
        }
    }
    for (const EvdevRange& range : kEvdevRanges) {
        if (code >= range.first_code && code <= range.last_code) {
            const std::uint32_t offset = static_cast<std::uint32_t>(code - range.first_code);
            return range.first_keysym + offset;
        }
    }
    return 0;
}

std::vector<std::uint16_t> KnownEvdevCodes() {
    std::vector<std::uint16_t> codes;
    for (const EvdevEntry& entry : kEvdevTable) {
        codes.push_back(entry.code);
    }
    for (const EvdevEntry& entry : kEvdevExtra) {
        codes.push_back(entry.code);
    }
    for (const EvdevRange& range : kEvdevRanges) {
        for (int code = range.first_code; code <= range.last_code; ++code) {
            codes.push_back(static_cast<std::uint16_t>(code));
        }
    }
    std::sort(codes.begin(), codes.end());
    codes.erase(std::unique(codes.begin(), codes.end()), codes.end());
    return codes;
}

}  // namespace lwf::linuxkeys
