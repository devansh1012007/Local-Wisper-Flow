// Issue #83: the Wayland GlobalShortcuts portal hotkey backend - the pure
// decisions, the config row, and (under LWF_HAVE_DBUS) the listener against a
// stand-in portal exported on a private session bus. The live cases skip
// unless DBUS_SESSION_BUS_ADDRESS is set (run under dbus-run-session).
#include <doctest/doctest.h>

#include "core/HotkeyTracker.h"
#include "os/LinuxHotkeyPortalModel.h"
#include "os/LinuxReloadScope.h"
#include "os/LinuxPlatform.h"
#include "test_env.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "core/SettingsStore.h"
#include "ui/tui/SettingsMenuModel.h"

#ifdef LWF_HAVE_DBUS
#include "os/LinuxDbus.h"
#include "os/LinuxHotkeyPortal.h"
#endif

using namespace lwf::linuxplatform;

namespace {

Binding MakeBinding(BindingRole role, std::vector<std::uint32_t> keys) {
    Binding binding;
    binding.role = role;
    binding.keys = std::move(keys);
    binding.label = HotkeyBinding::Serialize(binding);
    return binding;
}

const std::string kXmlWith =
    "<node><interface name=\"org.freedesktop.DBus.Properties\"></interface>"
    "<interface name='org.freedesktop.portal.GlobalShortcuts'>"
    "<method name=\"CreateSession\"></method></interface></node>";
const std::string kXmlWithout =
    "<node><interface name=\"org.freedesktop.DBus.Properties\"></interface>"
    "<interface name=\"org.freedesktop.impl.portal.GlobalShortcuts\"></interface>"
    "<interface name=\"org.freedesktop.portal.GlobalShortcutsX\"></interface></node>";

}  // namespace

// ---- Pure model -----------------------------------------------------------

TEST_CASE("wayland hotkey backend parses its three values strictly and rejects everything else") {
    CHECK(*ParseWaylandHotkeyBackend("auto") == WaylandHotkeyBackend::Auto);
    CHECK(*ParseWaylandHotkeyBackend("portal") == WaylandHotkeyBackend::Portal);
    CHECK(*ParseWaylandHotkeyBackend("off") == WaylandHotkeyBackend::Off);
    CHECK_FALSE(ParseWaylandHotkeyBackend("Auto").has_value());
    CHECK_FALSE(ParseWaylandHotkeyBackend("portal ").has_value());
    CHECK_FALSE(ParseWaylandHotkeyBackend(" portal").has_value());
    CHECK_FALSE(ParseWaylandHotkeyBackend("PORTAL").has_value());
    CHECK_FALSE(ParseWaylandHotkeyBackend("").has_value());
    CHECK_FALSE(ParseWaylandHotkeyBackend("evdev").has_value());
    CHECK(std::string(ToString(WaylandHotkeyBackend::Auto)) == "auto");
    CHECK(std::string(ToString(WaylandHotkeyBackend::Portal)) == "portal");
    CHECK(std::string(ToString(WaylandHotkeyBackend::Off)) == "off");
}

TEST_CASE("the portal probe classifies interface evidence, absence and every other failure") {
    CHECK(ClassifyPortalProbe(true, "", kXmlWith) == PortalProbeResult::Supported);
    CHECK(ClassifyPortalProbe(true, "", kXmlWithout) == PortalProbeResult::Unsupported);
    CHECK(ClassifyPortalProbe(true, "", "<node></node>") == PortalProbeResult::Unsupported);
    CHECK(ClassifyPortalProbe(false, kDBusErrorUnknownMethod, "") == PortalProbeResult::Unsupported);
    CHECK(ClassifyPortalProbe(false, kDBusErrorUnknownInterface, "") == PortalProbeResult::Unsupported);
    CHECK(ClassifyPortalProbe(false, kDBusErrorUnknownObject, "") == PortalProbeResult::Unsupported);
    // A GDBus Properties.Get on a missing interface answers InvalidArgs: not
    // evidence of absence, so the verdict stays Unavailable.
    CHECK(ClassifyPortalProbe(false, "org.freedesktop.DBus.Error.InvalidArgs", "") ==
          PortalProbeResult::Unavailable);
    CHECK(ClassifyPortalProbe(false, "org.freedesktop.DBus.Error.NoReply", "") ==
          PortalProbeResult::Unavailable);
    CHECK(ClassifyPortalProbe(false, "org.freedesktop.DBus.Error.ServiceUnknown", "") ==
          PortalProbeResult::Unavailable);
    CHECK(ClassifyPortalProbe(false, "org.freedesktop.DBus.Error.Disconnected", "") ==
          PortalProbeResult::Unavailable);
    CHECK(ClassifyPortalProbe(false, "", "") == PortalProbeResult::Unavailable);
}

TEST_CASE("portal introspection matches the interface name only as a whole quoted value") {
    CHECK(PortalXmlExportsGlobalShortcuts(kXmlWith));
    CHECK(PortalXmlExportsGlobalShortcuts(
        "<interface name=\"org.freedesktop.portal.GlobalShortcuts\"/>"));
    CHECK_FALSE(PortalXmlExportsGlobalShortcuts(kXmlWithout));
    CHECK_FALSE(PortalXmlExportsGlobalShortcuts(
        "<interface name=\"org.freedesktop.impl.portal.GlobalShortcuts\"/>"));
    CHECK_FALSE(PortalXmlExportsGlobalShortcuts(
        "<interface name=\"org.freedesktop.portal.GlobalShortcuts.Session\"/>"));
    CHECK_FALSE(PortalXmlExportsGlobalShortcuts("org.freedesktop.portal.GlobalShortcuts"));
    CHECK_FALSE(PortalXmlExportsGlobalShortcuts(std::string(kMaxPortalIntrospectionBytes + 1, 'x') +
                                                kXmlWith));
}

TEST_CASE("portal shortcut ids and descriptions are fixed per role and empty bindings are skipped") {
    const std::vector<Binding> bindings = {
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kCtrl, HotkeyBinding::kWin}),
        MakeBinding(BindingRole::HandsFreeToggle, {HotkeyBinding::kCtrl, HotkeyBinding::kShift, 'H'}),
        MakeBinding(BindingRole::Cancel, {HotkeyBinding::kEscape}),
        MakeBinding(BindingRole::CommandMode, {HotkeyBinding::kCtrl, 'K'}),
        MakeBinding(BindingRole::PasteLast, {HotkeyBinding::kCtrl, 'V'}),
        MakeBinding(BindingRole::PasteLast, {}),
    };
    const std::vector<PortalShortcut> shortcuts = ShortcutsForBindings(bindings);
    REQUIRE(shortcuts.size() == 5);
    CHECK(shortcuts[0].id == "push-to-talk");
    CHECK(shortcuts[1].id == "hands-free-toggle");
    CHECK(shortcuts[2].id == "cancel");
    CHECK(shortcuts[3].id == "command-mode");
    CHECK(shortcuts[4].id == "paste-last");
    CHECK(shortcuts[0].description == "Hold to talk (Local WisperFlow)");
    CHECK(shortcuts[2].description == "Cancel the current dictation");
    CHECK(shortcuts[0].keys == std::vector<std::uint32_t>{HotkeyBinding::kCtrl, HotkeyBinding::kWin});
    CHECK(SameShortcutSet(shortcuts, ShortcutsForBindings(bindings)));
    CHECK_FALSE(SameShortcutSet(shortcuts, ShortcutsForBindings({bindings[0]})));
    std::vector<Binding> rekeyed = bindings;
    rekeyed[3].keys = {HotkeyBinding::kCtrl, 'J'};
    CHECK_FALSE(SameShortcutSet(shortcuts, ShortcutsForBindings(rekeyed)));
}

TEST_CASE("preferred triggers follow the xdg shortcuts spec and are omitted for chords it cannot express") {
    CHECK(PreferredTriggerForKeys({HotkeyBinding::kCtrl, 'K'}) == "CTRL+k");
    CHECK(PreferredTriggerForKeys({'A'}) == "a");
    CHECK(PreferredTriggerForKeys({HotkeyBinding::kCtrl, HotkeyBinding::kShift, HotkeyBinding::kAlt,
                                  'H'}) == "CTRL+ALT+SHIFT+h");
    CHECK(PreferredTriggerForKeys({HotkeyBinding::kLeftAlt, HotkeyBinding::kWin, 'F' + 0}) == "ALT+LOGO+f");
    CHECK(PreferredTriggerForKeys({HotkeyBinding::kEscape}) == "Escape");
    CHECK(PreferredTriggerForKeys({HotkeyBinding::kSpace}) == "space");
    CHECK(PreferredTriggerForKeys({'1'}) == "1");
    CHECK(PreferredTriggerForKeys({HotkeyBinding::kF1}) == "F1");
    CHECK(PreferredTriggerForKeys({'9' + 0}) == "9");
    // Modifier-only chords (the default Ctrl+Win, a lone RightAlt) have no
    // key identifier to offer; neither do second non-modifier keys.
    CHECK(PreferredTriggerForKeys({HotkeyBinding::kCtrl, HotkeyBinding::kWin}).empty());
    CHECK(PreferredTriggerForKeys({HotkeyBinding::kRightAlt}).empty());
    CHECK(PreferredTriggerForKeys({'A', 'B'}).empty());
    CHECK(PreferredTriggerForKeys({}).empty());
}

TEST_CASE("the hotkey backend plan prefers the portal on wayland, keeps x11 first and honors off") {
    const HotkeyBackendPlan x11 =
        PlanHotkeyBackend(true, false, WaylandHotkeyBackend::Portal, PortalProbeResult::Supported,
                          true, true);
    CHECK(x11.token == HotkeyBackendToken::X11);
    CHECK(x11.try_x11);
    CHECK_FALSE(x11.try_portal);
    CHECK(x11.try_evdev);

    const HotkeyBackendPlan portal = PlanHotkeyBackend(false, true, WaylandHotkeyBackend::Auto,
                                                       PortalProbeResult::Supported, false, true);
    CHECK(portal.token == HotkeyBackendToken::Portal);
    CHECK(portal.try_portal);
    CHECK_FALSE(portal.try_x11);
    CHECK_FALSE(portal.try_evdev);

    // Ubuntu 24.04 / GNOME 46: wanted, absent -> portal-unsupported, evdev or nothing.
    const HotkeyBackendPlan unsupported =
        PlanHotkeyBackend(false, true, WaylandHotkeyBackend::Portal, PortalProbeResult::Unsupported,
                          true, true);
    CHECK(unsupported.token == HotkeyBackendToken::PortalUnsupported);
    CHECK_FALSE(unsupported.try_portal);
    CHECK(unsupported.try_evdev);
    CHECK(PlanHotkeyBackend(false, true, WaylandHotkeyBackend::Auto, PortalProbeResult::Unsupported,
                            false, true)
              .token == HotkeyBackendToken::PortalUnsupported);

    CHECK(PlanHotkeyBackend(false, true, WaylandHotkeyBackend::Auto, PortalProbeResult::Unavailable,
                            false, true)
              .token == HotkeyBackendToken::None);
    CHECK(PlanHotkeyBackend(false, true, WaylandHotkeyBackend::Auto, PortalProbeResult::Unavailable,
                            true, true)
              .token == HotkeyBackendToken::Evdev);
    const HotkeyBackendPlan off = PlanHotkeyBackend(false, true, WaylandHotkeyBackend::Off,
                                                    PortalProbeResult::Supported, false, true);
    CHECK(off.token == HotkeyBackendToken::None);
    CHECK_FALSE(off.try_portal);
    CHECK(PlanHotkeyBackend(false, false, WaylandHotkeyBackend::Portal, PortalProbeResult::Supported,
                            false, true)
              .token == HotkeyBackendToken::None);
    CHECK(PlanHotkeyBackend(true, false, WaylandHotkeyBackend::Auto, PortalProbeResult::Supported,
                            false, false)
              .token == HotkeyBackendToken::None);
}

TEST_CASE("hotkey backend tokens and probe results render in a fixed vocabulary") {
    CHECK(std::string(ToString(HotkeyBackendToken::X11)) == "x11");
    CHECK(std::string(ToString(HotkeyBackendToken::Portal)) == "portal");
    CHECK(std::string(ToString(HotkeyBackendToken::PortalUnsupported)) == "portal-unsupported");
    CHECK(std::string(ToString(HotkeyBackendToken::Evdev)) == "evdev");
    CHECK(std::string(ToString(HotkeyBackendToken::None)) == "none");
    CHECK(std::string(ToString(PortalProbeResult::NotProbed)) == "not-probed");
    CHECK(std::string(ToString(PortalProbeResult::Supported)) == "supported");
    CHECK(std::string(ToString(PortalProbeResult::Unsupported)) == "unsupported");
    CHECK(std::string(ToString(PortalProbeResult::Unavailable)) == "unavailable");
}

// ---- Config row, TUI row, reload scope --------------------------------------

TEST_CASE("wayland_hotkey_backend is an additive string row with default auto and hot_apply") {
    const std::string path = lwf_test::TempPath("portal-config.json");
    std::remove(path.c_str());
    SettingsStore store(path);
    CHECK(store.GetString("wayland_hotkey_backend") == "auto");
    CHECK(store.IsHotApply("wayland_hotkey_backend"));
    store.SetString("wayland_hotkey_backend", "portal");
    CHECK(store.Save());
    SettingsStore reloaded(path);
    CHECK(reloaded.GetString("wayland_hotkey_backend") == "portal");
    // An unknown value is preserved verbatim and resolves to auto.
    reloaded.SetString("wayland_hotkey_backend", "sideways");
    CHECK(WaylandHotkeyBackendFromSettings(reloaded) == WaylandHotkeyBackend::Auto);
    CHECK(reloaded.GetString("wayland_hotkey_backend") == "sideways");
    CHECK(WaylandHotkeyBackendFromSettings(reloaded) != WaylandHotkeyBackend::Off);
    reloaded.SetString("wayland_hotkey_backend", "off");
    CHECK(WaylandHotkeyBackendFromSettings(reloaded) == WaylandHotkeyBackend::Off);
    std::remove(path.c_str());
}

TEST_CASE("wayland_hotkey_backend sits in the hotkeys group and is marked applies-now") {
    const std::string path = lwf_test::TempPath("portal-tui.json");
    std::remove(path.c_str());
    SettingsStore store(path);
    CHECK(SettingsMenuModel::LinuxKeyAppliesOnReload("wayland_hotkey_backend"));
    SettingsMenuModel walker(store);
    walker.Apply(SettingsMenuModel::Action::Enter);  // the first group is Hotkeys
    REQUIRE(walker.page() == SettingsMenuModel::Page::Items);
    bool found = false;
    for (const auto& row : walker.item_rows()) {
        if (row.key == "wayland_hotkey_backend") {
            found = true;
            CHECK(row.linux_applies_now);
        }
    }
    CHECK(found);
    std::remove(path.c_str());
}

TEST_CASE("reload scope lists wayland_hotkey_backend among the live keys") {
    const std::string path = lwf_test::TempPath("portal-reload.json");
    std::remove(path.c_str());
    SettingsStore store(path);
    std::vector<std::string> keys;
    for (const auto& entry : SettingsStore::Schema()) {
        keys.push_back(entry.key);
    }
    const lwf::linuxplatform::ReloadScope scope =
        lwf::linuxplatform::FormatReloadScope(keys, store);
    CHECK(scope.live_text.find("wayland_hotkey_backend") != std::string::npos);
    CHECK(scope.restart_only_text.find("wayland_hotkey_backend") == std::string::npos);
    std::remove(path.c_str());
}

#ifdef LWF_HAVE_DBUS
// ---- Live: the listener against a stand-in portal -------------------------

namespace {

using lwf::dbus::DbusArgReader;
using lwf::dbus::DbusArgWriter;
using lwf::dbus::DbusInterface;
using lwf::dbus::DbusMethodResult;
using lwf::dbus::SessionBus;

bool LiveBus() {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    return address != nullptr && *address != '\0';
}

std::string ReadToken(DbusArgReader& vardict, const char* wanted) {
    std::string found;
    vardict.ReadArray([&](DbusArgReader& entries) {
        while (!entries.AtEnd()) {
            entries.ReadDictEntry([&](DbusArgReader& entry) {
                std::string key;
                entry.ReadString(key, 256);
                entry.ReadVariant([&](DbusArgReader& value) {
                    std::string text;
                    if (value.ReadString(text, 256) && key == wanted) {
                        found = text;
                    }
                });
            });
        }
    });
    return found;
}

// A stand-in for org.freedesktop.portal.Desktop on the private test bus: it
// answers Introspect, creates sessions, binds shortcuts and emits the
// Response / Activated / Deactivated signals the real frontend emits. Its
// knobs are read on the dispatch thread; its counters are atomics.
class StandInPortal {
public:
    StandInPortal(bool with_interface, bool deny) : with_interface_(with_interface), deny_(deny) {}

    ~StandInPortal() { Shutdown(); }

    bool Start() {
        if (!bus_.Connect()) {
            return false;
        }
        if (!bus_.RequestName(kPortalBusName)) {
            return false;
        }
        DbusInterface introspectable;
        introspectable.name = kPortalIntrospectInterface;
        introspectable.methods["Introspect"] = [this](DbusArgReader&, DbusArgWriter& reply) {
            reply.WriteString(with_interface_ ? kXmlWith : kXmlWithout);
            return DbusMethodResult::Ok();
        };
        std::vector<DbusInterface> interfaces{introspectable};
        if (with_interface_) {
            DbusInterface shortcuts;
            shortcuts.name = kPortalGlobalShortcutsInterface;
            shortcuts.methods["CreateSession"] = [this](DbusArgReader& args, DbusArgWriter& reply) {
                return CreateSession(args, reply);
            };
            shortcuts.methods["BindShortcuts"] = [this](DbusArgReader& args, DbusArgWriter& reply) {
                return BindShortcuts(args, reply);
            };
            interfaces.push_back(shortcuts);
        }
        if (!bus_.ExportObject(kPortalObjectPath, interfaces)) {
            return false;
        }
        started_ = true;
        return true;
    }

    // Drops the name and the connection: the bus then announces
    // NameOwnerChanged(portal, owner, "") exactly as for a crashed portal.
    void Shutdown() {
        if (!started_) {
            return;
        }
        bus_.Shutdown();
        started_ = false;
    }

    bool started() const { return started_; }
    int sessions_created() const { return sessions_created_.load(); }
    int session_closes() const { return session_closes_.load(); }
    int request_closes() const { return request_closes_.load(); }
    int bind_calls() const { return bind_calls_.load(); }
    std::vector<std::string> bound_ids() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return bound_ids_;
    }
    std::string last_session_path() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_session_path_;
    }
    std::string last_parent_window() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_parent_window_;
    }

    // Broadcasts Activated/Deactivated for `id` on `session` ("" = the last one).
    bool EmitActivation(bool active, const std::string& id, const std::string& session = "") {
        std::string path = session;
        if (path.empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            path = last_session_path_;
        }
        return bus_.EmitSignal(kPortalObjectPath, kPortalGlobalShortcutsInterface,
                               active ? "Activated" : "Deactivated", [&](DbusArgWriter& args) {
                                   args.WriteObjectPath(path);
                                   args.WriteString(id);
                                   args.WriteInt64(1234);
                                   args.WriteArray("{sv}", [](DbusArgWriter&) {});
                               });
    }

private:
    DbusMethodResult CreateSession(DbusArgReader& args, DbusArgWriter& reply) {
        const std::string token = ReadToken(args, "handle_token");
        std::string session_token = ReadToken(args, "session_handle_token");
        if (session_token.empty()) {
            session_token = "session_" + token;
        }
        const std::string request = "/lwf/portal/request/" + token;
        const std::string session = "/lwf/portal/session/" + session_token;
        DbusInterface closable;
        closable.name = kPortalSessionInterface;
        closable.methods["Close"] = [this](DbusArgReader&, DbusArgWriter&) {
            ++session_closes_;
            return DbusMethodResult::Ok();
        };
        if (!bus_.ExportObject(session, {closable})) {
            return DbusMethodResult::Failed("cannot export the session");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            last_session_path_ = session;
        }
        ++sessions_created_;
        reply.WriteObjectPath(request);
        // The real frontend emits Response after returning the handle; the
        // queued signal leaves before the reply here, which the listener's
        // by-path inbox must survive.
        EmitResponse(request, 0, session, {});
        return DbusMethodResult::Ok();
    }

    DbusMethodResult BindShortcuts(DbusArgReader& args, DbusArgWriter& reply) {
        std::string session;
        args.ReadObjectPath(session);
        std::vector<std::string> ids;
        args.ReadArray([&](DbusArgReader& list) {
            while (!list.AtEnd()) {
                list.ReadStruct([&](DbusArgReader& item) {
                    std::string id;
                    item.ReadString(id, 256);
                    ids.push_back(id);
                    item.ReadArray([](DbusArgReader& vardict) {
                        while (!vardict.AtEnd()) {
                            vardict.Skip();
                        }
                    });
                });
            }
        });
        std::string parent_window = "unset";
        args.ReadString(parent_window, 256);
        std::string token = ReadToken(args, "handle_token");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            last_parent_window_ = parent_window;
            last_ids_ = ids;
        }
        ++bind_calls_;
        const std::string request = "/lwf/portal/request/" + token;
        DbusInterface closable;
        closable.name = kPortalRequestInterface;
        closable.methods["Close"] = [this](DbusArgReader&, DbusArgWriter&) {
            ++request_closes_;
            return DbusMethodResult::Ok();
        };
        bus_.ExportObject(request, {closable});
        reply.WriteObjectPath(request);
        if (deny_) {
            EmitResponse(request, 1, "", {});
        } else {
            EmitResponse(request, 0, "", ids);
        }
        return DbusMethodResult::Ok();
    }

    void EmitResponse(const std::string& path, std::uint32_t code, const std::string& session,
                      const std::vector<std::string>& ids) {
        bus_.EmitSignal(path, kPortalRequestInterface, "Response",
                        [&](DbusArgWriter& args) {
                            args.WriteUInt32(code);
                            args.WriteArray("{sv}", [&](DbusArgWriter& results) {
                                if (!session.empty()) {
                                    results.WriteDictEntry([&](DbusArgWriter& entry) {
                                        entry.WriteString("session_handle");
                                        entry.WriteVariant("s", [&](DbusArgWriter& value) {
                                            value.WriteString(session);
                                        });
                                    });
                                }
                                if (!ids.empty()) {
                                    results.WriteDictEntry([&](DbusArgWriter& entry) {
                                        entry.WriteString("shortcuts");
                                        entry.WriteVariant("a(sa{sv})", [&](DbusArgWriter& list) {
                                            list.WriteArray("(sa{sv})", [&](DbusArgWriter& items) {
                                                for (const std::string& id : ids) {
                                                    items.WriteStruct([&](DbusArgWriter& item) {
                                                        item.WriteString(id);
                                                        item.WriteArray("{sv}", [&](DbusArgWriter& vardict) {
                                                            vardict.WriteDictEntry([&](DbusArgWriter& field) {
                                                                field.WriteString("trigger_description");
                                                                field.WriteVariant("s", [](DbusArgWriter& text) {
                                                                    text.WriteString("CTRL+k");
                                                                });
                                                            });
                                                        });
                                                    });
                                                }
                                            });
                                        });
                                    });
                                }
                            });
                        });
    }

    SessionBus bus_;
    const bool with_interface_;
    const bool deny_;
    bool started_ = false;
    std::atomic<int> sessions_created_{0};
    std::atomic<int> session_closes_{0};
    std::atomic<int> request_closes_{0};
    std::atomic<int> bind_calls_{0};
    mutable std::mutex mutex_;
    std::string last_session_path_;
    std::string last_parent_window_;
    std::vector<std::string> last_ids_;
    std::vector<std::string> bound_ids_;
};

std::vector<Binding> TestBindings() {
    return {
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kCtrl, 'K'}),
        MakeBinding(BindingRole::Cancel, {HotkeyBinding::kEscape}),
    };
}

// Drains the listener's queue into the event types it holds. Waits (bounded)
// for the first event: the stand-in's dispatch thread flushes a queued
// signal on its next loop pass, so an emission is not instant.
std::vector<EngineEventType> Drain(LinuxHotkeyPortal& listener, int wait_ms = 2000) {
    std::vector<EngineEventType> types;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
        EngineEvent event;
        while (listener.PollEvent(event)) {
            types.push_back(event.type);
        }
        if (!types.empty() || std::chrono::steady_clock::now() >= deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    // Anything queued right behind the first event (a release chasing a
    // press) is collected too.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EngineEvent trailing;
    while (listener.PollEvent(trailing)) {
        types.push_back(trailing.type);
    }
    return types;
}

bool Has(const std::vector<EngineEventType>& types, EngineEventType type) {
    return std::find(types.begin(), types.end(), type) != types.end();
}

}  // namespace

TEST_CASE("portal probe reports unavailable when nothing on the bus owns the portal name") {
    if (!LiveBus()) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    SessionBus bus;
    REQUIRE(bus.Connect());
    CHECK(ProbeGlobalShortcutsPortal(bus, 2000) == PortalProbeResult::Unavailable);
}

TEST_CASE("portal probe reads the interface's presence from the stand-in portal's introspection") {
    if (!LiveBus()) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    SUBCASE("the interface is exported") {
        StandInPortal portal(/*with_interface=*/true, /*deny=*/false);
        REQUIRE(portal.Start());
        SessionBus bus;
        REQUIRE(bus.Connect());
        CHECK(ProbeGlobalShortcutsPortal(bus, 2000) == PortalProbeResult::Supported);
    }
    SUBCASE("the frontend exports nothing of GlobalShortcuts") {
        StandInPortal portal(/*with_interface=*/false, /*deny=*/false);
        REQUIRE(portal.Start());
        SessionBus bus;
        REQUIRE(bus.Connect());
        CHECK(ProbeGlobalShortcutsPortal(bus, 2000) == PortalProbeResult::Unsupported);
    }
}

TEST_CASE("portal hotkey: bind then activated reaches the tracker as a press and deactivated as a release") {
    if (!LiveBus()) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    StandInPortal portal(/*with_interface=*/true, /*deny=*/false);
    REQUIRE(portal.Start());
    LinuxHotkeyPortal listener(TestBindings(), HotkeyTracker::Options{});
    listener.Start();
    REQUIRE(listener.WaitUntilSettled(3000));
    CHECK(listener.HookInstalled());
    CHECK_FALSE(listener.BackendLost());
    CHECK(portal.sessions_created() == 1);
    CHECK(portal.bind_calls() == 1);
    // The daemon has no window: parent_window must be the empty string.
    CHECK(portal.last_parent_window() == "");
    CHECK(listener.SessionPath() == portal.last_session_path());

    REQUIRE(portal.EmitActivation(true, "push-to-talk"));
    std::vector<EngineEventType> types = Drain(listener);
    CHECK(Has(types, EngineEventType::PttPress));

    REQUIRE(portal.EmitActivation(false, "push-to-talk"));
    types = Drain(listener);
    CHECK(Has(types, EngineEventType::PttRelease));

    // A second activation inside the double-tap window is the hands-free
    // Toggle - the same chord semantics the X11 grab yields, which is the
    // point of feeding the shared tracker.
    REQUIRE(portal.EmitActivation(true, "push-to-talk"));
    types = Drain(listener);
    CHECK(Has(types, EngineEventType::Toggle));
    CHECK_FALSE(Has(types, EngineEventType::PttPress));
    REQUIRE(portal.EmitActivation(false, "push-to-talk"));
    // A release after a Toggle emits no PttRelease (R05-1), on this path too.
    CHECK_FALSE(Has(Drain(listener), EngineEventType::PttRelease));

    listener.Stop();
    CHECK(portal.session_closes() == 1);
    CHECK_FALSE(listener.HookInstalled());
    listener.Stop();  // idempotent
}

TEST_CASE("portal hotkey: a denied shortcuts dialog loses the backend and closes the session") {
    if (!LiveBus()) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    StandInPortal portal(/*with_interface=*/true, /*deny=*/true);
    REQUIRE(portal.Start());
    LinuxHotkeyPortal listener(TestBindings(), HotkeyTracker::Options{});
    listener.Start();
    REQUIRE(listener.WaitUntilSettled(3000));
    CHECK(listener.BackendLost());
    CHECK_FALSE(listener.HookInstalled());
    CHECK(portal.bind_calls() == 1);
    CHECK(portal.session_closes() == 1);
    // Nothing is half-registered: an activation after the loss reaches nothing.
    CHECK(portal.EmitActivation(true, "push-to-talk"));
    CHECK(Drain(listener).empty());
    listener.Stop();
}

TEST_CASE("portal hotkey: a changed binding set rebinds through a new session, an unchanged one does not") {
    if (!LiveBus()) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    StandInPortal portal(/*with_interface=*/true, /*deny=*/false);
    REQUIRE(portal.Start());
    LinuxHotkeyPortal listener(TestBindings(), HotkeyTracker::Options{});
    listener.Start();
    REQUIRE(listener.WaitUntilSettled(3000));
    REQUIRE(listener.HookInstalled());

    // Same chords again (a reload of an unrelated key): no new session.
    listener.UpdateBindings(TestBindings());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(portal.sessions_created() == 1);
    CHECK(portal.session_closes() == 0);

    // A changed chord: the old session is closed and a new one bound. The
    // handshake runs on the worker (bounded wait: the stand-in flushes each
    // response on its next dispatch pass).
    std::vector<Binding> rekeyed = TestBindings();
    rekeyed[0].keys = {HotkeyBinding::kCtrl, 'J'};
    listener.UpdateBindings(rekeyed);
    const auto rebind_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (portal.bind_calls() < 2 && std::chrono::steady_clock::now() < rebind_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(listener.WaitUntilSettled(5000));
    CHECK(portal.sessions_created() == 2);
    CHECK(portal.bind_calls() == 2);
    CHECK(portal.session_closes() == 1);
    CHECK(listener.HookInstalled());
    CHECK_FALSE(listener.BackendLost());
    // The new session's activations feed the tracker.
    REQUIRE(portal.EmitActivation(true, "push-to-talk"));
    CHECK(Has(Drain(listener), EngineEventType::PttPress));
    listener.Stop();
}

TEST_CASE("portal hotkey: the portal leaving the bus loses the backend and releases a held chord") {
    if (!LiveBus()) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    StandInPortal portal(/*with_interface=*/true, /*deny=*/false);
    REQUIRE(portal.Start());
    LinuxHotkeyPortal listener(TestBindings(), HotkeyTracker::Options{});
    listener.Start();
    REQUIRE(listener.WaitUntilSettled(3000));
    REQUIRE(listener.HookInstalled());

    REQUIRE(portal.EmitActivation(true, "push-to-talk"));
    REQUIRE(Has(Drain(listener), EngineEventType::PttPress));
    portal.Shutdown();  // NameOwnerChanged(portal, owner, "") reaches the listener
    REQUIRE(listener.WaitUntilSettled(3000));
    CHECK(listener.BackendLost());
    CHECK_FALSE(listener.HookInstalled());
    // The chord the portal had activated is released, so nothing stays held.
    CHECK(Has(Drain(listener), EngineEventType::PttRelease));
    listener.Stop();
}

TEST_CASE("portal hotkey: signals for another session or an unknown id are ignored and cancel needs arming") {
    if (!LiveBus()) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    StandInPortal portal(/*with_interface=*/true, /*deny=*/false);
    REQUIRE(portal.Start());
    LinuxHotkeyPortal listener(TestBindings(), HotkeyTracker::Options{});
    listener.Start();
    REQUIRE(listener.WaitUntilSettled(3000));
    REQUIRE(listener.HookInstalled());

    CHECK(portal.EmitActivation(true, "push-to-talk", "/lwf/portal/session/other"));
    CHECK(portal.EmitActivation(true, "not-a-shortcut"));
    CHECK(Drain(listener).empty());

    // Cancel is armed-gated by the tracker, exactly as on X11: a press
    // while disarmed produces nothing, the next press (after its release)
    // while armed produces Cancel.
    CHECK(portal.EmitActivation(true, "cancel"));
    CHECK_FALSE(Has(Drain(listener), EngineEventType::Cancel));
    CHECK(portal.EmitActivation(false, "cancel"));
    Drain(listener);
    listener.SetCancelArmed(true);
    CHECK(portal.EmitActivation(true, "cancel"));
    CHECK(Has(Drain(listener), EngineEventType::Cancel));
    listener.Stop();
}

TEST_CASE("portal hotkey: without a session bus start throws and nothing is left behind") {
    // A hung bus: the wrapper gives up connecting within its bound.
    lwf_test::SetEnv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/lwf-portal-bus");
    LinuxHotkeyPortal listener(TestBindings(), HotkeyTracker::Options{});
    CHECK_THROWS(listener.Start());
    CHECK_FALSE(listener.HookInstalled());
    listener.Stop();
    lwf_test::UnsetEnv("DBUS_SESSION_BUS_ADDRESS");
}

#endif  // LWF_HAVE_DBUS
