#pragma once

// Issue #83: the Wayland GlobalShortcuts portal hotkey backend - the pure
// decisions, with no D-Bus, X11 or bus state so they pin in the core suite.
//
// The evdev backend reads /dev/input, which the kernel grants to the `input`
// group only - and every process of that user may then read every keystroke.
// On desktops whose xdg-desktop-portal implements the GlobalShortcuts portal
// (org.freedesktop.portal.GlobalShortcuts) the daemon binds its chords there
// instead: the compositor owns the grab, the daemon only learns that one of
// its own shortcuts was activated, and no group membership is involved.
//
// Wire contract, from xdg-desktop-portal's data/org.freedesktop.portal.GlobalShortcuts.xml
// (identical from release 1.17.0, the first to carry it, through main at
// 383383e02538 on 2026-12-18): bus org.freedesktop.portal.Desktop, object
// /org/freedesktop/portal/desktop, interface org.freedesktop.portal.GlobalShortcuts;
// CreateSession(a{sv}) -> o, BindShortcuts(o session, a(sa{sv}) shortcuts,
// s parent_window, a{sv}) -> o, signals Activated/Deactivated(o session, s id,
// t timestamp, a{sv}); results arrive as org.freedesktop.portal.Request.Response(u, a{sv})
// on the request path. GNOME's backend first shipped in xdg-desktop-portal-gnome
// 48.rc (NEWS), so Ubuntu 24.04's GNOME 46 desktop does not export the
// interface - the probe below says so and the daemon falls back.

#include "core/HotkeyBinding.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lwf::linuxplatform {

// ---- Config ---------------------------------------------------------------
// Additive key `wayland_hotkey_backend` (default "auto").
enum class WaylandHotkeyBackend { Auto, Portal, Off };
inline constexpr const char* kWaylandHotkeyBackendKey = "wayland_hotkey_backend";
inline constexpr const char* kWaylandHotkeyBackendDefault = "auto";
// Strict: exactly "auto", "portal" or "off" (no case folding, no trimming).
std::optional<WaylandHotkeyBackend> ParseWaylandHotkeyBackend(const std::string& text);
const char* ToString(WaylandHotkeyBackend backend);

// ---- Probe ----------------------------------------------------------------
// Fixed vocabulary of the capability probe (doctor, status, daemon log).
enum class PortalProbeResult : std::uint8_t { NotProbed, Supported, Unsupported, Unavailable };
const char* ToString(PortalProbeResult result);

constexpr const char* kPortalBusName = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalObjectPath = "/org/freedesktop/portal/desktop";
constexpr const char* kPortalGlobalShortcutsInterface = "org.freedesktop.portal.GlobalShortcuts";
constexpr const char* kPortalRequestInterface = "org.freedesktop.portal.Request";
constexpr const char* kPortalSessionInterface = "org.freedesktop.portal.Session";
constexpr const char* kPortalIntrospectInterface = "org.freedesktop.DBus.Introspectable";
// D-Bus specification error names (pinned against libdbus in LinuxHotkeyPortal.cpp).
constexpr const char* kDBusErrorUnknownMethod = "org.freedesktop.DBus.Error.UnknownMethod";
constexpr const char* kDBusErrorUnknownInterface = "org.freedesktop.DBus.Error.UnknownInterface";
constexpr const char* kDBusErrorUnknownObject = "org.freedesktop.DBus.Error.UnknownObject";

// An Introspect reply larger than this is not scanned (Unavailable).
constexpr std::size_t kMaxPortalIntrospectionBytes = std::size_t{1} << 20;

// True when the introspection document exports the GlobalShortcuts
// interface: its exact name appears as a quoted attribute value. Pure.
bool PortalXmlExportsGlobalShortcuts(const std::string& xml);

// The probe's verdict from one Introspect round trip on the portal object:
//  - a reply: Supported when the document names the interface, else Unsupported
//    (a frontend without a GlobalShortcuts backend exports nothing of it);
//  - UnknownMethod / UnknownInterface / UnknownObject: Unsupported (the peer
//    has no such interface - measured: a GDBus frontend answers a call to an
//    interface it does not export with UnknownMethod);
//  - any other failure (NoReply, ServiceUnknown, Disconnected, ...): the
//    probe could not establish support, so Unavailable. Pure.
PortalProbeResult ClassifyPortalProbe(bool ok, const std::string& error_name,
                                      const std::string& introspection_xml);

// ---- Shortcuts ------------------------------------------------------------
struct PortalShortcut {
    std::string id;                // fixed per role (PortalShortcutId)
    std::string description;       // shown to the user in the portal's dialog
    std::string preferred_trigger; // XDG shortcuts-spec string, "" = none
    BindingRole role = BindingRole::PushToTalk;
    std::vector<std::uint32_t> keys;  // the chord fed to the tracker on Activated
};
const char* PortalShortcutId(BindingRole role);
std::string PortalShortcutDescription(BindingRole role);
// The "shortcuts XDG specification" trigger string (v0.1 draft: modifiers
// CTRL/ALT/SHIFT/NUM/LOGO, then a key identifier from xkbcommon-keysyms.h
// without the XKB_KEY_ prefix, joined by "+"). "" when the chord cannot be
// expressed: a modifier-only chord (the grammar requires a key) or a key
// with no xkb name. The trigger is only a SUGGESTION for the dialog - the
// user may pick another - so the daemon maps activations by id, never by trigger.
std::string PreferredTriggerForKeys(const std::vector<std::uint32_t>& keys);
// One shortcut per configured role, in binding order; an empty-key binding is skipped.
std::vector<PortalShortcut> ShortcutsForBindings(const std::vector<Binding>& bindings);
bool SameShortcutSet(const std::vector<PortalShortcut>& a, const std::vector<PortalShortcut>& b);

// ---- Backend selection ----------------------------------------------------
// Fixed vocabulary of the backend the factory will run (status, doctor, log).
enum class HotkeyBackendToken : std::uint8_t { X11, Portal, PortalUnsupported, Evdev, None };
const char* ToString(HotkeyBackendToken token);

struct HotkeyBackendPlan {
    HotkeyBackendToken token = HotkeyBackendToken::None;  // what will run (or be attempted)
    bool try_x11 = false;    // X11 session and built with X11
    bool try_portal = false; // Wayland, backend != Off, probe says Supported
    bool try_evdev = false;  // hotkey_evdev_enabled
};
// The one selection the factory, doctor and status all read: X11 grabs first
// on an X11 session; the portal on Wayland when it is wanted and supported;
// evdev whenever it is opted in (after a failed X11 or portal start too).
// PortalUnsupported is the Wayland state where the portal was wanted (auto
// or portal) and the desktop lacks it: no portal runs and evdev - or nothing
// - takes over. Pure.
HotkeyBackendPlan PlanHotkeyBackend(bool x11_session, bool wayland_session,
                                    WaylandHotkeyBackend wayland, PortalProbeResult portal,
                                    bool evdev_enabled, bool x11_built);

}  // namespace lwf::linuxplatform
