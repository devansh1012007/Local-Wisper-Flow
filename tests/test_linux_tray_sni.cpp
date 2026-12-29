// Issue #84 (part 3): the StatusNotifierItem's pure tables - the property
// values per state, the DBusMenu layout builder, the change diff and the
// event routing - plus ONE live case that exports the item on a real session
// bus and talks to it from a second connection. The live case skips unless
// DBUS_SESSION_BUS_ADDRESS is set (run under dbus-run-session).

#include <doctest/doctest.h>

#include "core/DictationFSM.h"
#include "core/Log.h"
#include "os/LinuxDbus.h"
#include "os/LinuxTray.h"
#include "os/LinuxTrayModel.h"
#include "os/LinuxTrayStateSource.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <dbus/dbus.h>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using lwf::tray::ActionForMenuEvent;
using lwf::tray::BuildMenuLayout;
using lwf::tray::DiffTrayViews;
using lwf::tray::FindMenuNode;
using lwf::tray::MakeTrayView;
using lwf::tray::MakeSniProperties;
using lwf::tray::MenuValue;
using lwf::tray::TrayAction;
using lwf::tray::TrayState;
using lwf::tray::TrayStateTracker;
using lwf::tray::TrayView;

namespace {

const TrayState kStates[] = {TrayState::Idle, TrayState::Listening, TrayState::Transcribing,
                             TrayState::Paused, TrayState::Error};
const char* const kWords[] = {"idle", "listening", "transcribing", "paused", "error"};
const char* const kStatus[] = {"Passive", "Active", "Active", "Active", "NeedsAttention"};

}  // namespace

TEST_CASE("sni properties: status, icon and tooltip per tray state") {
    for (std::size_t i = 0; i < 5; ++i) {
        const TrayView view = MakeTrayView(kStates[i], true);
        const auto props = MakeSniProperties(view);
        CHECK(props.status == kStatus[i]);
        CHECK(props.category == "ApplicationStatus");
        CHECK(props.id == "local-wisper-flow");
        CHECK(props.title == "Local WisperFlow");
        // The one themed icon the repo names; no variant is invented for the
        // attention or the overlay icon.
        CHECK(props.icon_name == "audio-input-microphone");
        CHECK(props.attention_icon_name == "audio-input-microphone");
        CHECK(props.overlay_icon_name.empty());
        CHECK(props.tooltip_icon_name == "audio-input-microphone");
        CHECK(props.tooltip_title == "Local WisperFlow");
        CHECK(props.tooltip_description == kWords[i]);
        CHECK(props.item_is_menu == false);
        CHECK(props.menu == "/MenuBar");
    }
    // Only Status and the tooltip's state word differ between states.
    const auto idle = MakeSniProperties(MakeTrayView(TrayState::Idle, true));
    const auto error = MakeSniProperties(MakeTrayView(TrayState::Error, false));
    CHECK(idle.status != error.status);
    CHECK(idle.tooltip_description != error.tooltip_description);
    CHECK(idle.icon_name == error.icon_name);
    CHECK(idle.title == error.title);
}

TEST_CASE("dbusmenu layout: ids, labels, flags and nesting as data") {
    const TrayView idle = MakeTrayView(TrayState::Idle, true);
    const auto root = BuildMenuLayout(idle);
    CHECK(root.id == 0);
    REQUIRE(root.Find("children-display") != nullptr);
    CHECK(root.Find("children-display")->text == "menu");
    REQUIRE(root.children.size() == 3);
    CHECK(root.children[0].children.empty());
    CHECK(root.children[1].children.empty());
    CHECK(root.children[2].children.empty());

    // Status row: disabled, never checkable.
    const auto& status = root.children[0];
    CHECK(status.id == 1);
    REQUIRE(status.Find("label") != nullptr);
    CHECK(status.Find("label")->text == "Status: idle");
    REQUIRE(status.Find("enabled") != nullptr);
    CHECK(status.Find("enabled")->boolean == false);
    CHECK(status.Find("checkable") == nullptr);
    CHECK(status.Find("toggle-state") == nullptr);

    // Pause row: enabled, checkable, unchecked while dictation is enabled.
    const auto& pause = root.children[1];
    CHECK(pause.id == 2);
    CHECK(pause.Find("label")->text == "Pause dictation");
    CHECK(pause.Find("enabled")->boolean == true);
    REQUIRE(pause.Find("checkable") != nullptr);
    CHECK(pause.Find("checkable")->boolean == true);
    CHECK(pause.Find("toggle-type")->text == "checkmark");
    REQUIRE(pause.Find("toggle-state") != nullptr);
    CHECK(pause.Find("toggle-state")->kind == MenuValue::Kind::Int32);
    CHECK(pause.Find("toggle-state")->integer == 0);

    // Settings row: enabled, plain.
    const auto& settings = root.children[2];
    CHECK(settings.id == 3);
    CHECK(settings.Find("label")->text == "Settings");
    CHECK(settings.Find("enabled")->boolean == true);
    CHECK(settings.Find("checkable") == nullptr);

    // Paused: the pause row reads Resume and is toggled; the status row
    // names the state. That is the whole difference between the two trees.
    const auto paused = BuildMenuLayout(MakeTrayView(TrayState::Paused, false));
    const auto* paused_pause = FindMenuNode(paused, 2);
    REQUIRE(paused_pause != nullptr);
    CHECK(paused_pause->Find("label")->text == "Resume dictation");
    CHECK(paused_pause->Find("toggle-state")->integer == 1);
    CHECK(FindMenuNode(paused, 1)->Find("label")->text == "Status: paused");
    CHECK_FALSE(FindMenuNode(paused, 2)->children.size() != 0);
    CHECK(FindMenuNode(root, 0) == &root);
    CHECK(FindMenuNode(root, 99) == nullptr);
    CHECK_FALSE(root == paused);
}

TEST_CASE("tray view diff names what a state change republishes") {
    const TrayView idle = MakeTrayView(TrayState::Idle, true);
    const TrayView listening = MakeTrayView(TrayState::Listening, true);
    const auto to_listening = DiffTrayViews(idle, listening);
    CHECK(to_listening.status_changed);
    CHECK(to_listening.tooltip_changed);
    CHECK(to_listening.menu_changed);  // the status row reads differently

    const TrayView transcribing = MakeTrayView(TrayState::Transcribing, true);
    const auto to_transcribing = DiffTrayViews(listening, transcribing);
    CHECK_FALSE(to_transcribing.status_changed);
    CHECK(to_transcribing.tooltip_changed);
    CHECK(to_transcribing.menu_changed);

    // Pausing changes the menu and the tooltip only (Status stays Active).
    const auto to_paused = DiffTrayViews(listening, MakeTrayView(TrayState::Paused, false));
    CHECK_FALSE(to_paused.status_changed);
    CHECK(to_paused.tooltip_changed);
    CHECK(to_paused.menu_changed);

    const auto same = DiffTrayViews(listening, listening);
    CHECK_FALSE(same.status_changed);
    CHECK_FALSE(same.tooltip_changed);
    CHECK_FALSE(same.menu_changed);
}

TEST_CASE("dbusmenu event routing: only a clicked action row is an action") {
    CHECK(ActionForMenuEvent(2, "clicked") == TrayAction::TogglePause);
    CHECK(ActionForMenuEvent(3, "clicked") == TrayAction::OpenSettings);
    CHECK(ActionForMenuEvent(1, "clicked") == TrayAction::NoOp);  // the status row
    CHECK(ActionForMenuEvent(99, "clicked") == TrayAction::NoOp);
    for (const char* event : {"hover", "opened", "closed", ""}) {
        CHECK(ActionForMenuEvent(2, event) == TrayAction::NoOp);
        CHECK(ActionForMenuEvent(3, event) == TrayAction::NoOp);
    }
}

// ---- live session bus -------------------------------------------------------

namespace {

// A raw libdbus connection that waits for the item's PropertiesChanged
// signal (the wrapper routes method calls only, so the test subscribes
// directly, like the dbus wrapper's own live test does).
class PropertiesChangedWaiter {
public:
    explicit PropertiesChangedWaiter(const std::string& address) {
        DBusError error;
        dbus_error_init(&error);
        connection_ = dbus_connection_open_private(address.c_str(), &error);
        dbus_error_free(&error);
        if (connection_ == nullptr) {
            return;
        }
        dbus_connection_set_exit_on_disconnect(connection_, FALSE);
        dbus_error_init(&error);
        dbus_bus_register(connection_, &error);
        dbus_error_free(&error);
        dbus_error_init(&error);
        dbus_bus_add_match(connection_,
                           "type='signal',interface='org.freedesktop.DBus.Properties',"
                           "path='/StatusNotifierItem'",
                           &error);
        if (dbus_error_is_set(&error)) {
            match_error_ = error.message != nullptr ? error.message : "add_match failed";
        }
        dbus_error_free(&error);
    }
    ~PropertiesChangedWaiter() {
        if (connection_ != nullptr) {
            dbus_connection_close(connection_);
            dbus_connection_unref(connection_);
        }
    }
    PropertiesChangedWaiter(const PropertiesChangedWaiter&) = delete;
    PropertiesChangedWaiter& operator=(const PropertiesChangedWaiter&) = delete;

    // True once the connection is on the bus and subscribed.
    bool Connected() const {
        return connection_ != nullptr && match_error_.empty();
    }
    const std::string& MatchError() const { return match_error_; }

    // True when a PropertiesChanged carrying `name` = `value` arrived within
    // timeout_ms.
    bool WaitFor(const std::string& name, const std::string& value, int timeout_ms) {
        if (connection_ == nullptr) {
            return false;
        }
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            while (DBusMessage* message = dbus_connection_pop_message(connection_)) {
                const bool match = Carries(message, name, value);
                dbus_message_unref(message);
                if (match) {
                    return true;
                }
            }
            dbus_connection_read_write_dispatch(connection_, 20);
        }
        return false;
    }

private:
    static bool Carries(DBusMessage* message, const std::string& name, const std::string& value) {
        if (!dbus_message_is_signal(message, "org.freedesktop.DBus.Properties", "PropertiesChanged")) {
            return false;
        }
        // The body is (s interface, a{sv} changed, as invalidated). Every
        // basic read goes through a const char* after a type check: libdbus
        // writes a pointer, so handing it a std::string corrupts the heap.
        DBusMessageIter args;
        if (!dbus_message_iter_init(message, &args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_STRING) {
            return false;
        }
        const char* interface = nullptr;
        dbus_message_iter_get_basic(&args, &interface);
        if (interface == nullptr || std::string(interface) != "org.kde.StatusNotifierItem") {
            return false;
        }
        if (!dbus_message_iter_next(&args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_ARRAY) {
            return false;
        }
        DBusMessageIter dict;
        dbus_message_iter_recurse(&args, &dict);
        while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter entry;
            dbus_message_iter_recurse(&dict, &entry);
            if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) {
                return false;
            }
            const char* key = nullptr;
            dbus_message_iter_get_basic(&entry, &key);
            if (!dbus_message_iter_next(&entry)) {
                return false;  // a dict entry with no value: not ours
            }
            // Recursing into a variant lands on its contained value directly
            // (observed: the sub-iterator reports the contained type); a
            // second recurse would run on a basic value and crash libdbus.
            DBusMessageIter contained;
            if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) {
                return false;  // recurse on a basic value crashes libdbus
            }
            dbus_message_iter_recurse(&entry, &contained);
            if (key != nullptr && name == key &&
                dbus_message_iter_get_arg_type(&contained) == DBUS_TYPE_STRING) {
                const char* text = nullptr;
                dbus_message_iter_get_basic(&contained, &text);
                return text != nullptr && value == text;
            }
            dbus_message_iter_next(&dict);
        }
        return false;
    }

    DBusConnection* connection_ = nullptr;
    std::string match_error_;
};

// A stand-in org.kde.StatusNotifierWatcher inside the test process, built on
// the wrapper: it answers the host check and the registration the way a real
// one does, and counts the registrations. Started and stopped to play a
// watcher that appears after the daemon and one that goes away and returns.
class StandInWatcher {
public:
    bool Start() {
        if (!bus_) {
            bus_ = std::make_unique<lwf::dbus::SessionBus>();
        }
        if (!bus_->Connect() || !bus_->RequestName("org.kde.StatusNotifierWatcher")) {
            bus_->Shutdown();
            return false;
        }
        lwf::dbus::DbusInterface watcher;
        watcher.name = "org.kde.StatusNotifierWatcher";
        watcher.methods["RegisterStatusNotifierItem"] = [this](lwf::dbus::DbusArgReader& args,
                                                               lwf::dbus::DbusArgWriter&) {
            std::string service;
            if (!args.ReadString(service)) {
                return lwf::dbus::DbusMethodResult::InvalidArgs("takes the item's service or path");
            }
            ++registrations;
            return lwf::dbus::DbusMethodResult::Ok();
        };
        lwf::dbus::DbusInterface properties;
        properties.name = "org.freedesktop.DBus.Properties";
        properties.methods["Get"] = [](lwf::dbus::DbusArgReader& args, lwf::dbus::DbusArgWriter& reply) {
            std::string interface;
            std::string name;
            if (!args.ReadString(interface) || !args.ReadString(name)) {
                return lwf::dbus::DbusMethodResult::InvalidArgs("Get takes an interface and a name");
            }
            if (interface != "org.kde.StatusNotifierWatcher" ||
                name != "IsStatusNotifierHostRegistered") {
                return lwf::dbus::DbusMethodResult::Error("org.freedesktop.DBus.Error.UnknownProperty",
                                                          "not ours");
            }
            reply.WriteVariant("b", [](lwf::dbus::DbusArgWriter& v) { v.WriteBoolean(true); });
            return lwf::dbus::DbusMethodResult::Ok();
        };
        return bus_->ExportObject("/StatusNotifierWatcher", {watcher, properties});
    }
    void Stop() { bus_->Shutdown(); }  // releases the name: NameOwnerChanged with no new owner
    std::atomic<int> registrations{0};

private:
    std::unique_ptr<lwf::dbus::SessionBus> bus_;
};

bool WaitFor(const std::atomic<int>& counter, int expected, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (counter.load() < expected && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return counter.load() >= expected;
}

bool NameOwned(const std::string& name) {
    lwf::dbus::SessionBus client;
    if (!client.Connect()) {
        return false;
    }
    bool owned = false;
    const auto result = client.CallMethod(
        "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", 2000,
        [&name](lwf::dbus::DbusArgWriter& args) { args.WriteString(name); },
        [&owned](lwf::dbus::DbusArgReader& reply) { reply.ReadBoolean(owned); });
    client.Shutdown();
    return result.ok && owned;
}

// The log lines logged after the most recent `marker` line. The ring keeps
// the last 512 lines process-wide, so cases count from a marker they wrote
// themselves instead of from the ring's start.
std::vector<std::string> LinesSince(const std::string& marker) {
    const std::vector<std::string> all = lwf::Log::RecentLines(512);
    std::size_t found = all.size();
    for (std::size_t i = all.size(); i > 0; --i) {
        if (all[i - 1].find(marker) != std::string::npos) {
            found = i - 1;
            break;
        }
    }
    if (found == all.size()) {
        return all;  // the marker is missing: everything is reported, so the caller fails
    }
    return std::vector<std::string>(all.begin() + static_cast<std::ptrdiff_t>(found) + 1, all.end());
}

// The assertion output of a failed call: the error the peer (or the wrapper)
// returned.
std::string Describe(const lwf::dbus::DbusCallResult& result) {
    return result.ok ? std::string("ok") : result.error_name + ": " + result.error_message;
}

std::string GetStringProperty(lwf::dbus::SessionBus& client, const std::string& name,
                              const std::string& interface, const std::string& path,
                              const std::string& destination) {
    std::string value;
    const auto result = client.CallMethod(
        destination, path, "org.freedesktop.DBus.Properties", "Get", 2000,
        [&name, &interface](lwf::dbus::DbusArgWriter& args) {
            args.WriteString(interface);
            args.WriteString(name);
        },
        [&value](lwf::dbus::DbusArgReader& reply) {
            reply.ReadVariant([&value](lwf::dbus::DbusArgReader& v) { v.ReadString(value); });
        });
    if (!result.ok) {
        return "ERROR: " + result.error_name;
    }
    return value;
}

}  // namespace

TEST_CASE("tray live: Start() without a tray host logs one Info line and tears down silently") {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    // This bus has no org.kde.StatusNotifierWatcher (a desktop with a tray
    // host would make the host check succeed; that case skips below).
    lwf::tray::TrayStateTracker tracker(nullptr, true);
    lwf::tray::TrayActions actions;
    std::atomic<bool> toggled{false};
    std::atomic<bool> settings{false};
    actions.toggle_pause = [&toggled] { toggled.store(true); };
    actions.open_settings = [&settings] { settings.store(true); };
    lwf::tray::LinuxTray tray;
    const std::string marker = "tray-test-marker-" + std::to_string(::getpid());
    lwf::Log::Info(marker);
    if (tray.Start(tracker, std::move(actions))) {
        MESSAGE("skipped: a StatusNotifierWatcher with a registered host answered on this bus");
        tray.Stop();
        return;
    }
    std::vector<std::string> lines = LinesSince(marker);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].find("[INFO] tray: no tray host - the StatusNotifierWatcher did not answer "
                        "(org.freedesktop.DBus.Error.ServiceUnknown)") != std::string::npos);
    CHECK(lines[0].find("[WARN]") == std::string::npos);
    CHECK_FALSE(tray.Attached());
    // Nothing was exported, so the teardown has nothing to complain about.
    tray.Stop();
    lines = LinesSince(marker);
    CHECK(lines.size() == 1);
    // The tracker keeps working without a sink.
    tracker.OnFsmState(State::IDLE);
    CHECK(tracker.Current().state == TrayState::Idle);
}

TEST_CASE("tray live: a late StatusNotifierWatcher registers the item and a returning one registers it "
          "again") {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    lwf::tray::TrayStateTracker tracker(nullptr, true);
    const auto make_actions = []() {
        lwf::tray::TrayActions actions;
        actions.toggle_pause = [] {};
        actions.open_settings = [] {};
        return actions;
    };
    std::atomic<int> watcher_changes{0};
    lwf::tray::LinuxTray tray;
    tray.SetWatcherListener([&watcher_changes] { ++watcher_changes; });
    // The daemon starts before the shell: no watcher, no host. The item is
    // not attached, and the tray keeps watching the bus.
    if (tray.Start(tracker, make_actions())) {
        MESSAGE("skipped: a StatusNotifierWatcher with a registered host answered on this bus");
        tray.Stop();
        return;
    }
    CHECK_FALSE(tray.Attached());
    CHECK_FALSE(NameOwned(lwf::tray::LinuxTray::ItemBusName()));

    StandInWatcher watcher;
    if (!watcher.Start()) {
        MESSAGE("skipped: org.kde.StatusNotifierWatcher is owned by another connection on this bus");
        tray.Stop();
        return;
    }
    // The tray learns of the watcher from the bus, with no call from here.
    REQUIRE(WaitFor(watcher_changes, 1, 3000));
    // The daemon's reaction, on its main thread: the startup completes.
    CHECK(tray.Start(tracker, make_actions()));
    CHECK(tray.Attached());
    CHECK(tray.Registered());
    CHECK(watcher.registrations.load() == 1);
    CHECK(NameOwned(lwf::tray::LinuxTray::ItemBusName()));
    REQUIRE(tray.WaitUntilIdleFor(2000));

    // The watcher goes away: the item stays exported and is marked
    // unregistered - nothing is torn down, no new connection is made.
    watcher.Stop();
    REQUIRE(WaitFor(watcher_changes, 2, 3000));
    tray.HandleWatcherChange();
    CHECK(tray.Attached());
    CHECK_FALSE(tray.Registered());
    CHECK(NameOwned(lwf::tray::LinuxTray::ItemBusName()));

    // It returns: the same item registers again, once.
    REQUIRE(watcher.Start());
    REQUIRE(WaitFor(watcher_changes, 3, 3000));
    tray.HandleWatcherChange();
    CHECK(tray.Registered());
    CHECK(watcher.registrations.load() == 2);
    CHECK(NameOwned(lwf::tray::LinuxTray::ItemBusName()));
    // A change the tray already handled does not register again.
    tray.HandleWatcherChange();
    CHECK(watcher.registrations.load() == 2);

    tray.Stop();
    CHECK_FALSE(NameOwned(lwf::tray::LinuxTray::ItemBusName()));
    watcher.Stop();
}

TEST_CASE("tray live: a second connection reads the item, fires the pause action and sees a "
          "PropertiesChanged") {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    PropertiesChangedWaiter waiter(address);
    INFO(waiter.MatchError());
    REQUIRE(waiter.Connected());

    lwf::tray::TrayStateTracker tracker(nullptr, true);
    std::atomic<bool> toggled{false};
    std::atomic<bool> settings{false};
    lwf::tray::LinuxTray tray;
    lwf::tray::TrayActions actions;
    actions.toggle_pause = [&toggled] { toggled.store(true); };
    actions.open_settings = [&settings] { settings.store(true); };
    // No watcher exists on this bus: attach without the host check.
    REQUIRE(tray.Attach(tracker, std::move(actions)));
    CHECK(tray.Attached());
    REQUIRE(tray.WaitUntilIdleFor(2000));  // the initial snapshot is published
    const std::string destination = lwf::tray::LinuxTray::ItemBusName();

    lwf::dbus::SessionBus client;
    REQUIRE(client.Connect());
    // Properties.Get on the exported item.
    CHECK(GetStringProperty(client, "Category", "org.kde.StatusNotifierItem", "/StatusNotifierItem",
                            destination) == "ApplicationStatus");
    CHECK(GetStringProperty(client, "Status", "org.kde.StatusNotifierItem", "/StatusNotifierItem",
                            destination) == "Passive");
    CHECK(GetStringProperty(client, "Id", "org.kde.StatusNotifierItem", "/StatusNotifierItem",
                            destination) == "local-wisper-flow");

    // The menu layout: the specification's u(ia{sv}av) body (the reader
    // reports each argument's own signature, so the node is pinned from the
    // struct on), three rows under the root, revision 1.
    std::uint32_t revision = 0;
    std::int32_t root_id = 0;
    int rows = 0;
    std::string layout_signature;
    const auto layout = client.CallMethod(
        destination, "/MenuBar", "com.canonical.dbusmenu", "GetLayout", 2000,
        [](lwf::dbus::DbusArgWriter& args) {
            args.WriteInt32(0);
            args.WriteInt32(-1);
            args.WriteStringArray({});
        },
        [&revision, &root_id, &rows, &layout_signature](lwf::dbus::DbusArgReader& reply) {
            reply.ReadUInt32(revision);
            layout_signature = reply.Signature();  // the layout struct: (ia{sv}av)
            reply.ReadStruct([&root_id, &rows](lwf::dbus::DbusArgReader& layout) {
                layout.ReadInt32(root_id);
                // (ia{sv}av): properties, then the children variants.
                layout.ReadArray([](lwf::dbus::DbusArgReader&) {});  // a{sv}
                layout.ReadArray([&rows](lwf::dbus::DbusArgReader& children) {
                    while (!children.AtEnd()) {
                        children.ReadVariant([&rows](lwf::dbus::DbusArgReader& node) {
                            std::int32_t id = 0;
                            node.ReadStruct([&](lwf::dbus::DbusArgReader& fields) {
                                fields.ReadInt32(id);
                                rows += 1;
                            });
                        });
                    }
                });
            });
        });
    INFO(Describe(layout));
    REQUIRE(layout.ok);
    CHECK(layout_signature == "(ia{sv}av)");
    CHECK(root_id == 0);
    CHECK(rows == 3);
    CHECK(revision == 1);

    // Event(2, "clicked") fires the TogglePause action.
    const auto event = client.CallMethod(
        destination, "/MenuBar", "com.canonical.dbusmenu", "Event", 2000,
        [](lwf::dbus::DbusArgWriter& args) {
            args.WriteInt32(2);
            args.WriteString("clicked");
            args.WriteVariant("s", [](lwf::dbus::DbusArgWriter& v) { v.WriteString(""); });
            args.WriteUInt32(0);
        });
    INFO(Describe(event));
    REQUIRE(event.ok);
    CHECK(toggled.load());
    CHECK_FALSE(settings.load());

    // A click on the status row (1) is a no-op: it still answers, and the
    // settings action (the only other action) did not fire.
    toggled.store(false);
    const auto status_row = client.CallMethod(
        destination, "/MenuBar", "com.canonical.dbusmenu", "Event", 2000,
        [](lwf::dbus::DbusArgWriter& args) {
            args.WriteInt32(1);
            args.WriteString("clicked");
            args.WriteVariant("s", [](lwf::dbus::DbusArgWriter& v) { v.WriteString(""); });
            args.WriteUInt32(0);
        });
    INFO(Describe(status_row));
    REQUIRE(status_row.ok);
    CHECK_FALSE(toggled.load());
    CHECK_FALSE(settings.load());

    // SecondaryActivate also toggles pause; Activate opens settings.
    const auto secondary = client.CallMethod(destination, "/StatusNotifierItem",
                                             "org.kde.StatusNotifierItem", "SecondaryActivate", 2000,
                                             [](lwf::dbus::DbusArgWriter& args) {
                                                 args.WriteInt32(0);
                                                 args.WriteInt32(0);
                                             });
    INFO(Describe(secondary));
    REQUIRE(secondary.ok);
    CHECK(toggled.load());
    const auto activate = client.CallMethod(destination, "/StatusNotifierItem",
                                            "org.kde.StatusNotifierItem", "Activate", 2000,
                                            [](lwf::dbus::DbusArgWriter& args) {
                                                args.WriteInt32(0);
                                                args.WriteInt32(0);
                                            });
    INFO(Describe(activate));
    REQUIRE(activate.ok);
    CHECK(settings.load());

    // A state change on the tracker reaches the bus as PropertiesChanged for
    // Status within 1 s, and the menu layout gets a new revision.
    tracker.OnFsmState(State::CAPTURING);
    INFO(waiter.MatchError());
    CHECK(waiter.WaitFor("Status", "Active", 1000));
    const auto after = client.CallMethod(
        destination, "/MenuBar", "com.canonical.dbusmenu", "GetLayout", 2000,
        [](lwf::dbus::DbusArgWriter& args) {
            args.WriteInt32(0);
            args.WriteInt32(-1);
            args.WriteStringArray({});
        },
        [&revision](lwf::dbus::DbusArgReader& reply) { reply.ReadUInt32(revision); });
    INFO(Describe(after));
    REQUIRE(after.ok);
    CHECK(revision == 2);

    // Shutdown order: the sink is detached, both objects unexported, the
    // name released - a Properties.Get afterwards no longer finds the item.
    tray.Stop();
    CHECK_FALSE(tray.Attached());
    const auto gone = client.CallMethod(
        destination, "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get", 500,
        [](lwf::dbus::DbusArgWriter& args) {
            args.WriteString("org.kde.StatusNotifierItem");
            args.WriteString("Status");
        });
    CHECK_FALSE(gone.ok);
    // The tracker keeps working without a sink.
    tracker.OnFsmState(State::IDLE);
    CHECK(tracker.Current().state == TrayState::Idle);
    client.Shutdown();
}
