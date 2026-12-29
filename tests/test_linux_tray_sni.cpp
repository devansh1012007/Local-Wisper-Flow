// Issue #84 (part 3): the StatusNotifierItem's pure tables - the property
// values per state, the DBusMenu layout builder, the change diff and the
// event routing - plus the live cases that export the item on a real session
// bus and talk to it from a second connection. The live cases skip unless a
// session bus can be resolved (run under dbus-run-session).

#include <doctest/doctest.h>

#include "core/DictationFSM.h"
#include "core/ErrorCode.h"
#include "core/Log.h"
#include "os/LinuxDbus.h"
#include "os/LinuxTray.h"
#include "os/LinuxTrayModel.h"
#include "os/LinuxTrayStateSource.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <dbus/dbus.h>
#include <iterator>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <tuple>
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

using lwf::dbus::DbusArgReader;
using lwf::dbus::DbusArgWriter;
using lwf::dbus::DbusCallResult;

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
        // The two properties the specification lists that carry no state for
        // this item: it owns no window and has no animated icon.
        CHECK(props.window_id == 0);
        CHECK(props.attention_movie_name.empty());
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
    // Every node states its type; this menu has standard rows only (the
    // specification's other type, "separator", is not used here).
    REQUIRE(root.Find("type") != nullptr);
    CHECK(root.Find("type")->text == "standard");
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

    // Pause row: enabled, checkable, ticked while dictation is paused. The
    // label names the state the tick shows, so a ticked row never reads as
    // the opposite of the truth.
    const auto& pause = root.children[1];
    CHECK(pause.id == 2);
    CHECK(pause.Find("label")->text == "Paused");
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
    for (const auto& row : root.children) {
        INFO("row " << row.id);
        REQUIRE(row.Find("type") != nullptr);
        CHECK(row.Find("type")->text == "standard");
        CHECK(row.Find("type")->kind == MenuValue::Kind::String);
    }

    // Paused: the same row is ticked and the status row names the state.
    // That is the whole difference between the two trees.
    const auto paused = BuildMenuLayout(MakeTrayView(TrayState::Paused, false));
    const auto* paused_pause = FindMenuNode(paused, 2);
    REQUIRE(paused_pause != nullptr);
    CHECK(paused_pause->Find("label")->text == "Paused");
    CHECK(paused_pause->Find("toggle-state")->integer == 1);
    CHECK(*paused_pause->Find("label") == *pause.Find("label"));
    CHECK(*paused_pause->Find("toggle-state") != *pause.Find("toggle-state"));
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
            Stall(stall_registration_);
            ++registrations;
            return lwf::dbus::DbusMethodResult::Ok();
        };
        lwf::dbus::DbusInterface properties;
        properties.name = "org.freedesktop.DBus.Properties";
        properties.methods["Get"] = [this](lwf::dbus::DbusArgReader& args, lwf::dbus::DbusArgWriter& reply) {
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
            Stall(stall_probe_);
            reply.WriteVariant("b", [](lwf::dbus::DbusArgWriter& v) { v.WriteBoolean(true); });
            return lwf::dbus::DbusMethodResult::Ok();
        };
        return bus_->ExportObject("/StatusNotifierWatcher", {watcher, properties});
    }
    void Stop() { bus_->Shutdown(); }  // releases the name: NameOwnerChanged with no new owner
    // What a real watcher does once the shell's host is up: the broadcast the
    // tray reacts to.
    bool EmitHostRegistered() {
        return bus_->EmitSignal("/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
                                "StatusNotifierHostRegistered");
    }
    // A watcher that is up but too busy to answer in time: the next host
    // probe / registration sleeps past the tray's 2 s bound before replying
    // (a reply that arrives later is dropped by libdbus).
    void StallNextProbe() { stall_probe_.store(kStallMs); }
    void StallNextRegistration() { stall_registration_.store(kStallMs); }
    std::atomic<int> registrations{0};

private:
    static constexpr int kStallMs = 2500;  // the tray gives up after 2000 ms
    static void Stall(std::atomic<int>& milliseconds) {
        const int ms = milliseconds.exchange(0);
        if (ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
    }
    std::atomic<int> stall_probe_{0};
    std::atomic<int> stall_registration_{0};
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

TEST_CASE("tray live: forged watcher signals from another connection are ignored") {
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
    StandInWatcher watcher;
    if (!watcher.Start()) {
        MESSAGE("skipped: org.kde.StatusNotifierWatcher is owned by another connection on this bus");
        return;
    }
    if (!tray.Start(tracker, make_actions())) {
        MESSAGE("skipped: the stand-in watcher did not answer");
        tray.Stop();
        watcher.Stop();
        return;
    }
    CHECK(tray.Registered());
    CHECK(watcher.registrations.load() == 1);
    CHECK(watcher_changes.load() == 0);  // the watcher owned its name before the tray subscribed
    const std::string marker = "tray-forge-marker-" + std::to_string(::getpid());
    lwf::Log::Info(marker);

    // A connection that is neither the bus nor the watcher sends the three
    // signals the tray reacts to, shaped exactly like the real ones.
    lwf::dbus::SessionBus forger;
    REQUIRE(forger.Connect());
    const auto forge = [&](const char* interface, const char* member,
                          const lwf::dbus::DbusArgAppender& body) {
        return forger.EmitSignal("/StatusNotifierWatcher", interface, member, body);
    };
    const auto owner_change = [](const char* old_owner, const char* new_owner) {
        return [old_owner, new_owner](DbusArgWriter& body) {
            body.WriteString("org.kde.StatusNotifierWatcher");
            body.WriteString(old_owner);
            body.WriteString(new_owner);
        };
    };
    REQUIRE(forge("org.freedesktop.DBus", "NameOwnerChanged", owner_change(":1.0", "")));
    REQUIRE(forge("org.freedesktop.DBus", "NameOwnerChanged", owner_change("", ":1.99")));
    REQUIRE(forge("org.kde.StatusNotifierWatcher", "StatusNotifierHostRegistered", nullptr));
    // Longer than a dispatch round trip: had anything been delivered, the
    // listener would have run by now.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(watcher_changes.load() == 0);
    tray.HandleWatcherChange();
    CHECK(tray.Registered());
    CHECK(tray.Attached());
    CHECK(watcher.registrations.load() == 1);
    // No "went away" and no second registration line.
    std::size_t tray_lines = 0;
    for (const std::string& line : LinesSince(marker)) {
        if (line.find("tray:") != std::string::npos) {
            ++tray_lines;
        }
    }
    CHECK(tray_lines == 0);

    tray.Stop();
    CHECK_FALSE(NameOwned(lwf::tray::LinuxTray::ItemBusName()));
    forger.Shutdown();
    watcher.Stop();
}

TEST_CASE("tray live: a StatusNotifierHostRegistered from the watcher that has the item does not "
          "register it again") {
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
    StandInWatcher watcher;
    if (!watcher.Start()) {
        MESSAGE("skipped: org.kde.StatusNotifierWatcher is owned by another connection on this bus");
        return;
    }
    if (!tray.Start(tracker, make_actions())) {
        MESSAGE("skipped: the stand-in watcher did not answer");
        tray.Stop();
        watcher.Stop();
        return;
    }
    CHECK(tray.Registered());
    CHECK(watcher.registrations.load() == 1);
    // Login: the shell's host registers a moment after the daemon did, and
    // the watcher announces it. The watcher already has the item.
    REQUIRE(watcher.EmitHostRegistered());
    REQUIRE(WaitFor(watcher_changes, 1, 3000));
    tray.HandleWatcherChange();
    CHECK(tray.Registered());
    CHECK(watcher.registrations.load() == 1);
    // The signal is handled once: a second pass registers nothing either.
    tray.HandleWatcherChange();
    CHECK(watcher.registrations.load() == 1);

    // An owner change still registers again, once, and the new owner's own
    // host signal adds nothing on top.
    watcher.Stop();
    REQUIRE(WaitFor(watcher_changes, 2, 3000));
    tray.HandleWatcherChange();
    CHECK_FALSE(tray.Registered());
    CHECK(watcher.registrations.load() == 1);
    REQUIRE(watcher.Start());
    REQUIRE(WaitFor(watcher_changes, 3, 3000));
    REQUIRE(watcher.EmitHostRegistered());
    REQUIRE(WaitFor(watcher_changes, 4, 3000));
    tray.HandleWatcherChange();
    CHECK(tray.Registered());
    CHECK(watcher.registrations.load() == 2);

    tray.Stop();
    watcher.Stop();
}

TEST_CASE("tray retry schedule: 5 s, 15 s and 60 s after a failure, then nothing until reset") {
    using lwf::tray::TrayRetrySchedule;
    using Clock = std::chrono::steady_clock;
    CHECK(TrayRetrySchedule::Describe() == "5 s, 15 s and 60 s");
    TrayRetrySchedule schedule;
    const Clock::time_point t0{};
    // The first pass after a failure arms the first delay.
    CHECK(schedule.retries_left() == 3);
    CHECK_FALSE(schedule.RetryDue(t0));
    CHECK_FALSE(schedule.RetryDue(t0 + std::chrono::seconds(4)));
    CHECK(schedule.RetryDue(t0 + std::chrono::seconds(5)));
    CHECK(schedule.retries_left() == 2);
    // A retry fires once, not once per pass until the next delay.
    CHECK_FALSE(schedule.RetryDue(t0 + std::chrono::seconds(5)));
    CHECK_FALSE(schedule.RetryDue(t0 + std::chrono::seconds(19)));
    CHECK(schedule.RetryDue(t0 + std::chrono::seconds(20)));
    CHECK(schedule.retries_left() == 1);
    CHECK_FALSE(schedule.RetryDue(t0 + std::chrono::seconds(79)));
    CHECK(schedule.RetryDue(t0 + std::chrono::seconds(80)));
    CHECK(schedule.retries_left() == 0);
    // Bounded: the schedule is used up, however long the owner keeps asking.
    CHECK_FALSE(schedule.RetryDue(t0 + std::chrono::hours(24)));
    CHECK_FALSE(schedule.RetryDue(t0 + std::chrono::hours(48)));
    // A registration resets it: the next failure starts over.
    schedule.Reset();
    CHECK(schedule.retries_left() == 3);
    CHECK_FALSE(schedule.RetryDue(t0 + std::chrono::hours(48)));
    CHECK(schedule.RetryDue(t0 + std::chrono::hours(48) + std::chrono::seconds(5)));
}

TEST_CASE("tray live: a watcher that times out once is asked again by the next Start()") {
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
    StandInWatcher watcher;
    if (!watcher.Start()) {
        MESSAGE("skipped: org.kde.StatusNotifierWatcher is owned by another connection on this bus");
        return;
    }
    // 1. The host probe times out (the shell's main thread is busy at
    //    login). The tray is not attached and the watcher is still up, so no
    //    signal will ever announce it: the owner's retry calls Start() again.
    watcher.StallNextProbe();
    const std::string marker = "tray-timeout-marker-" + std::to_string(::getpid());
    lwf::Log::Info(marker);
    CHECK_FALSE(tray.Start(tracker, make_actions()));
    CHECK_FALSE(tray.Attached());
    CHECK(NameOwned(lwf::tray::LinuxTray::ItemBusName()) == false);
    CHECK(tray.Start(tracker, make_actions()));
    CHECK(tray.Attached());
    CHECK(tray.Registered());
    CHECK(watcher.registrations.load() == 1);
    // The timed-out probe logged its outcome once; the registration logged
    // its own.
    std::size_t tray_lines = 0;
    for (const std::string& line : LinesSince(marker)) {
        if (line.find("tray:") != std::string::npos) {
            ++tray_lines;
        }
    }
    CHECK(tray_lines == 2);

    // 2. The registration times out on a watcher change: the item stays
    //    exported and unregistered, and the same Start() the owner runs on
    //    SIGHUP (and on its retry) registers it - no signal needed.
    watcher.StallNextRegistration();
    watcher.Stop();
    REQUIRE(WaitFor(watcher_changes, 1, 3000));
    tray.HandleWatcherChange();
    CHECK(tray.Attached());
    CHECK_FALSE(tray.Registered());
    CHECK(watcher.registrations.load() == 1);
    REQUIRE(watcher.Start());
    REQUIRE(WaitFor(watcher_changes, 2, 3000));
    tray.HandleWatcherChange();
    CHECK(tray.Attached());
    CHECK_FALSE(tray.Registered());  // the stalled call did not answer in time
    // The stalled call still completes on the watcher's side, late: a watcher
    // that does not deduplicate lists the item twice, which is why the tray
    // registers again rather than waiting for a signal.
    REQUIRE(WaitFor(watcher.registrations, 2, 5000));
    CHECK(tray.Start(tracker, make_actions()));
    CHECK(tray.Registered());
    CHECK(watcher.registrations.load() == 3);

    tray.Stop();
    watcher.Stop();
}

TEST_CASE("tray live: a client polling the item's bus name never reads an empty Status") {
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
    const std::string destination = lwf::tray::LinuxTray::ItemBusName();
    // A second connection that asks for Status as fast as it can while the
    // item is attached and stopped again and again: every answer must be a
    // spec status, never the "" of a default-constructed view.
    std::atomic<bool> stop_polling{false};
    std::atomic<int> poller_ready{0};
    std::atomic<int> answered{0};
    std::atomic<int> empty{0};
    std::atomic<int> other{0};
    std::thread poller([&] {
        lwf::dbus::SessionBus client;
        if (!client.Connect()) {
            return;
        }
        poller_ready.store(1);
        while (!stop_polling.load()) {
            std::string status;
            const auto result = client.CallMethod(
                destination, "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get", 300,
                [](DbusArgWriter& args) {
                    args.WriteString("org.kde.StatusNotifierItem");
                    args.WriteString("Status");
                },
                [&status](DbusArgReader& reply) {
                    reply.ReadVariant([&status](DbusArgReader& v) { v.ReadString(status); });
                },
                /*log_reply_error=*/false);
            if (result.ok) {
                ++answered;
                if (status.empty()) {
                    ++empty;
                } else if (status != "Passive" && status != "Active" && status != "NeedsAttention") {
                    ++other;
                }
            }
        }
        client.Shutdown();
    });
    REQUIRE(WaitFor(poller_ready, 1, 3000));
    // Three seconds of attach/stop cycles. The call's timeout is three dispatch
    // periods of the item (a reply is written on the next one), and a call a
    // Stop() drops costs the poller one timeout, so it keeps polling.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    int cycles = 0;
    while (std::chrono::steady_clock::now() < until) {
        lwf::tray::LinuxTray tray;
        REQUIRE(tray.Attach(tracker, make_actions()));
        // Attached for a moment, so the poller meets the exported item; the
        // window under test is the attach itself, which every cycle repeats.
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        tray.Stop();
        ++cycles;
    }
    CHECK(cycles > 5);
    stop_polling.store(true);
    poller.join();
    CHECK(answered.load() > 0);
    CHECK(empty.load() == 0);
    CHECK(other.load() == 0);
}

TEST_CASE("tray live: Attach() after a Start() that found no host attaches the item") {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr) {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    if (NameOwned("org.kde.StatusNotifierWatcher")) {
        MESSAGE("skipped: a StatusNotifierWatcher is on this bus");
        return;
    }
    lwf::tray::TrayStateTracker tracker(nullptr, true);
    lwf::tray::LinuxTray tray;
    const auto make_actions = []() {
        lwf::tray::TrayActions actions;
        actions.toggle_pause = [] {};
        actions.open_settings = [] {};
        return actions;
    };
    // No host: connected, not attached.
    CHECK_FALSE(tray.Start(tracker, make_actions()));
    CHECK_FALSE(tray.Attached());
    CHECK(tray.Attach(tracker, make_actions()));
    CHECK(tray.Attached());
    CHECK(NameOwned(lwf::tray::LinuxTray::ItemBusName()));
    tray.Stop();
    CHECK_FALSE(tray.Attached());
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
        destination, "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get", 300,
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

// ---- live session bus: the exported item under a second connection ---------

namespace {

const char kItemInterface[] = "org.kde.StatusNotifierItem";
const char kItemPath[] = "/StatusNotifierItem";
const char kMenuInterface[] = "com.canonical.dbusmenu";
const char kMenuPath[] = "/MenuBar";
const char kPropertiesInterface[] = "org.freedesktop.DBus.Properties";

// True when no session bus can be resolved at all (neither
// $DBUS_SESSION_BUS_ADDRESS nor the runtime-dir socket): the live cases skip.
bool NoSessionBus() {
    return lwf::dbus::ResolveSessionBusAddress().empty();
}

// An item attached to a fresh tracker (no watcher is needed: Attach skips
// the host check) and a second connection that talks to it. The tracker may
// be driven before Attach so the item starts from a non-idle state.
class LiveItem {
public:
    explicit LiveItem(bool dictation_enabled = true) : tracker(nullptr, dictation_enabled) {
        actions.toggle_pause = [this] { toggled.store(true); };
        actions.open_settings = [this] { settings.store(true); };
    }
    ~LiveItem() {
        tray.Stop();
        client.Shutdown();
    }
    LiveItem(const LiveItem&) = delete;
    LiveItem& operator=(const LiveItem&) = delete;

    // Attaches and, unless told otherwise, waits for the worker to publish
    // the tracker's snapshot, so a case that drives the tracker and then
    // reads the bus never races the worker.
    bool Attach(bool wait_for_worker = true) {
        return tray.Attach(tracker, std::move(actions)) &&
               (!wait_for_worker || tray.WaitUntilIdleFor(2000)) && client.Connect();
    }

    // One method call on the exported item; `path` selects the object.
    DbusCallResult Call(const std::string& path, const std::string& interface,
                        const std::string& member,
                        const lwf::dbus::DbusArgAppender& append = nullptr,
                        const lwf::dbus::DbusReplyReader& read_reply = nullptr,
                        int timeout_ms = 2000) {
        return client.CallMethod(destination, path, interface, member, timeout_ms, append,
                                 read_reply);
    }

    DbusCallResult Get(const std::string& name, std::string& value) {
        return Call(kItemPath, kPropertiesInterface, "Get",
                    [&name](DbusArgWriter& args) {
                        args.WriteString(kItemInterface);
                        args.WriteString(name);
                    },
                    [&value](DbusArgReader& reply) {
                        reply.ReadVariant([&value](DbusArgReader& v) { v.ReadString(value); });
                    });
    }

    lwf::tray::TrayStateTracker tracker;
    lwf::tray::LinuxTray tray;
    lwf::dbus::SessionBus client;
    std::atomic<bool> toggled{false};
    std::atomic<bool> settings{false};
    const std::string destination = lwf::tray::LinuxTray::ItemBusName();

private:
    lwf::tray::TrayActions actions;
};

// Collects an a{sv} reply body: every key, and the string (or object path)
// value of the entries whose variant holds one.
struct StringDictionary {
    std::set<std::string> keys;
    std::map<std::string, std::string> strings;

    void Read(DbusArgReader& reply) {
        reply.ReadArray([&](DbusArgReader& entries) {
            // A failed read stops advancing, so the loop must stop with it.
            while (!entries.AtEnd() && !entries.Failed()) {
                entries.ReadDictEntry([&](DbusArgReader& entry) {
                    std::string key;
                    entry.ReadString(key);
                    keys.insert(key);
                    entry.ReadVariant([&](DbusArgReader& value) {
                        if (value.ArgType() == DBUS_TYPE_STRING) {
                            value.ReadString(strings[key]);
                        } else if (value.ArgType() == DBUS_TYPE_OBJECT_PATH) {
                            value.ReadObjectPath(strings[key]);
                        } else {
                            value.Skip();
                        }
                    });
                });
            }
        });
    }
};

}  // namespace

TEST_CASE("tray live: Properties.GetAll answers an a{sv} dictionary holding every item property") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());

    StringDictionary all;
    std::string signature;
    const DbusCallResult result =
        item.Call(kItemPath, kPropertiesInterface, "GetAll",
                  [](DbusArgWriter& args) { args.WriteString(kItemInterface); },
                  [&all, &signature](DbusArgReader& reply) {
                      signature = reply.Signature();  // pinned before the read consumes it
                      all.Read(reply);
                  });
    INFO(Describe(result));
    REQUIRE(result.ok);
    CHECK(signature == "a{sv}");
    // The specification's property set, each as one {key: variant} entry.
    CHECK(all.keys == std::set<std::string>({"Category", "Id", "Title", "Status", "WindowId",
                                             "IconName", "AttentionIconName", "OverlayIconName",
                                             "IconPixmap", "AttentionIconPixmap", "OverlayIconPixmap",
                                             "AttentionMovieName", "ToolTip", "ItemIsMenu", "Menu"}));
    CHECK(all.strings.at("Category") == "ApplicationStatus");
    CHECK(all.strings.at("Id") == "local-wisper-flow");
    CHECK(all.strings.at("Title") == "Local WisperFlow");
    CHECK(all.strings.at("Status") == "Passive");
    CHECK(all.strings.at("IconName") == "audio-input-microphone");
    CHECK(all.strings.at("OverlayIconName") == "");
    CHECK(all.strings.at("AttentionMovieName") == "");
    CHECK(all.strings.at("Menu") == "/MenuBar");

    // An interface the object does not implement is UnknownInterface.
    const DbusCallResult other =
        item.Call(kItemPath, kPropertiesInterface, "GetAll",
                  [](DbusArgWriter& args) { args.WriteString("org.example.Other"); });
    CHECK_FALSE(other.ok);
    CHECK(other.error_name == "org.freedesktop.DBus.Error.UnknownInterface");
}

namespace {

// A duration in whole milliseconds, for the assertion output.
long Millis(std::chrono::steady_clock::duration elapsed) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
}

// Appends an "ai" of `count` entries, all `value`.
void AppendInt32Array(DbusArgWriter& args, std::size_t count, std::int32_t value) {
    args.WriteArray("i", [&](DbusArgWriter& array) {
        for (std::size_t i = 0; i < count; ++i) {
            array.WriteInt32(value);
        }
    });
}

// Appends an "as" of `count` distinct names.
void AppendStringArray(DbusArgWriter& args, std::size_t count) {
    args.WriteArray("s", [&](DbusArgWriter& array) {
        for (std::size_t i = 0; i < count; ++i) {
            array.WriteString("p" + std::to_string(i));
        }
    });
}

// Reads an a(ia{sv}) reply into "id: sorted property names".
std::map<std::int32_t, std::set<std::string>> ReadGroup(DbusArgReader& reply) {
    std::map<std::int32_t, std::set<std::string>> group;
    reply.ReadArray([&](DbusArgReader& items) {
        while (!items.AtEnd() && !items.Failed()) {
            items.ReadStruct([&](DbusArgReader& item) {
                std::int32_t id = 0;
                item.ReadInt32(id);
                group[id];  // the entry counts even when no property was asked for
                item.ReadArray([&](DbusArgReader& properties) {
                    while (!properties.AtEnd() && !properties.Failed()) {
                        properties.ReadDictEntry([&](DbusArgReader& entry) {
                            std::string key;
                            entry.ReadString(key);
                            entry.ReadVariant([](DbusArgReader& value) { value.Skip(); });
                            group[id].insert(key);
                        });
                    }
                });
            });
        }
    });
    return group;
}

}  // namespace

TEST_CASE("tray live: GetGroupProperties answers the asked rows and refuses oversized lists at "
          "once") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());

    const auto group = [&](std::size_t id_count, std::size_t name_count, std::int32_t id) {
        std::map<std::int32_t, std::set<std::string>> entries;
        const auto start = std::chrono::steady_clock::now();
        const DbusCallResult result =
            item.Call(kMenuPath, kMenuInterface, "GetGroupProperties",
                      [&](DbusArgWriter& args) {
                          AppendInt32Array(args, id_count, id);
                          AppendStringArray(args, name_count);
                      },
                      [&entries](DbusArgReader& reply) { entries = ReadGroup(reply); });
        const auto elapsed = std::chrono::steady_clock::now() - start;
        INFO(Describe(result) << " after " << Millis(elapsed) << " ms");
        return std::make_tuple(result, entries, elapsed);
    };

    // The legitimate shape: known ids answer, unknown ones are left out, and
    // only the asked properties travel.
    {
        std::map<std::int32_t, std::set<std::string>> entries;
        const DbusCallResult result = item.Call(
            kMenuPath, kMenuInterface, "GetGroupProperties",
            [](DbusArgWriter& args) {
                args.WriteArray("i", [](DbusArgWriter& array) {
                    array.WriteInt32(1);
                    array.WriteInt32(2);
                    array.WriteInt32(99);
                });
                args.WriteStringArray({"label"});
            },
            [&entries](DbusArgReader& reply) { entries = ReadGroup(reply); });
        INFO(Describe(result));
        REQUIRE(result.ok);
        CHECK(entries.size() == 2);
        REQUIRE(entries.count(1) != 0);
        CHECK(entries.at(1) == std::set<std::string>({"label"}));
        REQUIRE(entries.count(2) != 0);
        CHECK(entries.at(2) == std::set<std::string>({"label"}));
        CHECK(entries.count(99) == 0);
    }
    // An empty id list means every item of the layout (root included).
    {
        std::map<std::int32_t, std::set<std::string>> entries;
        const DbusCallResult result = item.Call(
            kMenuPath, kMenuInterface, "GetGroupProperties",
            [](DbusArgWriter& args) {
                args.WriteArray("i", [](DbusArgWriter&) {});
                args.WriteArray("s", [](DbusArgWriter&) {});
            },
            [&entries](DbusArgReader& reply) { entries = ReadGroup(reply); });
        INFO(Describe(result));
        REQUIRE(result.ok);
        CHECK(entries.size() == 4);
        for (std::int32_t id = 0; id <= 3; ++id) {
            INFO("id " << id);
            CHECK(entries.count(id) != 0);
        }
        CHECK(entries.at(0).count("children-display") != 0);
        CHECK(entries.at(2).count("label") != 0);
        CHECK(entries.at(2).count("toggle-state") != 0);
    }

    // Exactly the caps is still answered; one more id or one more name is
    // InvalidArgs. The caps are the exported contract, so the test reads them.
    {
        auto [result, entries, elapsed] = group(lwf::tray::kMaxGroupIds, 1, 1);
        INFO(Describe(result));
        CHECK(result.ok);
        CHECK(entries.size() == 1);  // every entry names the same row
        CHECK(Millis(elapsed) < 1000);
    }
    {
        auto [result, entries, elapsed] = group(lwf::tray::kMaxGroupIds + 1, 0, 1);
        INFO(Describe(result));
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == "org.freedesktop.DBus.Error.InvalidArgs");
        CHECK(entries.empty());
    }
    {
        auto [result, entries, elapsed] = group(1, lwf::tray::kMaxPropertyNames + 1, 1);
        INFO(Describe(result));
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == "org.freedesktop.DBus.Error.InvalidArgs");
        CHECK(entries.empty());
    }

    // The amplification probe: a six-digit id list and a five-digit name list
    // (what took the dispatch thread minutes before the caps) is refused
    // at once, and the item keeps answering.
    {
        auto [result, entries, elapsed] = group(100000, 20000, 1);
        INFO(Describe(result) << " elapsed " << Millis(elapsed) << " ms");
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == "org.freedesktop.DBus.Error.InvalidArgs");
        CHECK(Millis(elapsed) < 1000);
    }
    {
        bool need_update = true;
        const DbusCallResult about =
            item.Call(kMenuPath, kMenuInterface, "AboutToShow",
                      [](DbusArgWriter& args) { args.WriteInt32(0); },
                      [&need_update](DbusArgReader& reply) { reply.ReadBoolean(need_update); });
        INFO(Describe(about));
        REQUIRE(about.ok);
        CHECK_FALSE(need_update);
    }

    // The other list-taking methods are bounded the same way.
    {
        const DbusCallResult layout = item.Call(
            kMenuPath, kMenuInterface, "GetLayout",
            [](DbusArgWriter& args) {
                args.WriteInt32(0);
                args.WriteInt32(-1);
                AppendStringArray(args, lwf::tray::kMaxPropertyNames + 1);
            });
        INFO(Describe(layout));
        CHECK_FALSE(layout.ok);
        CHECK(layout.error_name == "org.freedesktop.DBus.Error.InvalidArgs");
        const DbusCallResult about_group = item.Call(
            kMenuPath, kMenuInterface, "AboutToShowGroup",
            [&](DbusArgWriter& args) { AppendInt32Array(args, lwf::tray::kMaxGroupIds + 1, 0); });
        INFO(Describe(about_group));
        CHECK_FALSE(about_group.ok);
        CHECK(about_group.error_name == "org.freedesktop.DBus.Error.InvalidArgs");
    }
}

TEST_CASE("tray live: AboutToShow and AboutToShowGroup name the ids they do not know") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());

    bool need_update = true;
    const DbusCallResult root = item.Call(
        kMenuPath, kMenuInterface, "AboutToShow",
        [](DbusArgWriter& args) { args.WriteInt32(0); },
        [&need_update](DbusArgReader& reply) { reply.ReadBoolean(need_update); });
    INFO(Describe(root));
    REQUIRE(root.ok);
    CHECK_FALSE(need_update);  // the layout is always current

    const DbusCallResult unknown = item.Call(
        kMenuPath, kMenuInterface, "AboutToShow",
        [](DbusArgWriter& args) { args.WriteInt32(99); });
    INFO(Describe(unknown));
    CHECK_FALSE(unknown.ok);
    CHECK(unknown.error_name == "org.freedesktop.DBus.Error.InvalidArgs");

    const auto about_group = [&](std::vector<std::int32_t> ids) {
        std::vector<std::int32_t> updates;
        std::vector<std::int32_t> errors;
        const DbusCallResult result = item.Call(
            kMenuPath, kMenuInterface, "AboutToShowGroup",
            [&ids](DbusArgWriter& args) {
                args.WriteArray("i", [&ids](DbusArgWriter& array) {
                    for (std::int32_t id : ids) {
                        array.WriteInt32(id);
                    }
                });
            },
            [&updates, &errors](DbusArgReader& reply) {
                const auto read = [](std::vector<std::int32_t>& into) {
                    return [&into](DbusArgReader& array) {
                        while (!array.AtEnd() && !array.Failed()) {
                            std::int32_t value = 0;
                            if (!array.ReadInt32(value)) {
                                return;
                            }
                            into.push_back(value);
                        }
                    };
                };
                reply.ReadArray(read(updates));
                reply.ReadArray(read(errors));
            });
        INFO(Describe(result));
        return std::make_tuple(result, updates, errors);
    };

    // Unknown ids are listed as errors; a mix still answers.
    {
        auto [result, updates, errors] = about_group({0, 99, 2, -1});
        REQUIRE(result.ok);
        CHECK(updates.empty());
        CHECK(errors == std::vector<std::int32_t>({99, -1}));
    }
    // When no id is known the call itself is an error.
    {
        auto [result, updates, errors] = about_group({99, 98});
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == "org.freedesktop.DBus.Error.InvalidArgs");
    }
    // No ids: nothing to show, nothing to report.
    {
        auto [result, updates, errors] = about_group({});
        REQUIRE(result.ok);
        CHECK(updates.empty());
        CHECK(errors.empty());
    }
}

namespace {

// Every exported method with its valid arguments; the trailing-argument test
// appends one more value to each. `valid_error` names the error the VALID
// call answers with (Set is read-only by design); empty means it succeeds.
struct ExportedMethod {
    const char* path;
    const char* interface;
    const char* member;
    const char* valid_error;
    void (*append)(DbusArgWriter&);
};

const ExportedMethod kExportedMethods[] = {
    {kItemPath, kItemInterface, "Activate", "",
     [](DbusArgWriter& a) { a.WriteInt32(0); a.WriteInt32(0); }},
    {kItemPath, kItemInterface, "SecondaryActivate", "",
     [](DbusArgWriter& a) { a.WriteInt32(0); a.WriteInt32(0); }},
    {kItemPath, kItemInterface, "Scroll", "",
     [](DbusArgWriter& a) { a.WriteInt32(1); a.WriteString("vertical"); }},
    {kItemPath, kItemInterface, "ContextMenuEvent", "",
     [](DbusArgWriter& a) { a.WriteInt32(0); a.WriteInt32(0); }},
    {kItemPath, kPropertiesInterface, "Get", "",
     [](DbusArgWriter& a) { a.WriteString(kItemInterface); a.WriteString("Status"); }},
    {kItemPath, kPropertiesInterface, "Set", "org.freedesktop.DBus.Error.PropertyReadOnly",
     [](DbusArgWriter& a) {
         a.WriteString(kItemInterface);
         a.WriteString("Status");
         a.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString("Passive"); });
     }},
    {kItemPath, kPropertiesInterface, "GetAll", "",
     [](DbusArgWriter& a) { a.WriteString(kItemInterface); }},
    {kMenuPath, kMenuInterface, "GetLayout", "",
     [](DbusArgWriter& a) { a.WriteInt32(0); a.WriteInt32(0); a.WriteStringArray({}); }},
    {kMenuPath, kMenuInterface, "GetGroupProperties", "",
     [](DbusArgWriter& a) {
         a.WriteArray("i", [](DbusArgWriter&) {});
         a.WriteStringArray({});
     }},
    {kMenuPath, kMenuInterface, "GetProperty", "",
     [](DbusArgWriter& a) { a.WriteInt32(1); a.WriteString("label"); }},
    {kMenuPath, kMenuInterface, "Event", "",
     [](DbusArgWriter& a) {
         a.WriteInt32(2);
         a.WriteString("clicked");
         a.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString(""); });
         a.WriteUInt32(0);
     }},
    {kMenuPath, kMenuInterface, "AboutToShow", "", [](DbusArgWriter& a) { a.WriteInt32(0); }},
    {kMenuPath, kMenuInterface, "AboutToShowGroup", "",
     [](DbusArgWriter& a) { a.WriteArray("i", [](DbusArgWriter&) {}); }},
};

}  // namespace

TEST_CASE("tray live: a trailing argument on any exported method is InvalidArgs and runs nothing") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());
    REQUIRE(std::size(kExportedMethods) == 13);  // every handler the item exports

    for (const ExportedMethod& method : kExportedMethods) {
        INFO(method.member);
        // The valid call alone: answered as the method promises.
        const DbusCallResult valid = item.Call(method.path, method.interface, method.member,
                                               method.append);
        CHECK(valid.ok == (method.valid_error[0] == '\0'));
        if (method.valid_error[0] != '\0') {
            CHECK(valid.error_name == method.valid_error);
        }
        // One value too many: refused, and no action runs for it.
        item.toggled.store(false);
        item.settings.store(false);
        const DbusCallResult trailing = item.Call(
            method.path, method.interface, method.member, [&method](DbusArgWriter& args) {
                method.append(args);
                args.WriteInt32(0);
            });
        CHECK_FALSE(trailing.ok);
        CHECK(trailing.error_name == "org.freedesktop.DBus.Error.InvalidArgs");
        CHECK_FALSE(item.toggled.load());
        CHECK_FALSE(item.settings.load());
    }

    // The item still answers after thirteen refused calls.
    std::string status;
    REQUIRE(item.Get("Status", status).ok);
    CHECK(status == "Passive");
}

namespace {

// Counts the change signals the item emits, from a raw connection that
// subscribes to all of them.
class SignalCounter {
public:
    explicit SignalCounter(const std::string& address) {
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
        for (const char* rule : {"type='signal',path='/StatusNotifierItem',"
                                 "interface='org.freedesktop.DBus.Properties'",
                                 "type='signal',path='/MenuBar',interface='com.canonical.dbusmenu'",
                                 "type='signal',path='/StatusNotifierItem',"
                                 "interface='org.kde.StatusNotifierItem'"}) {
            dbus_error_init(&error);
            dbus_bus_add_match(connection_, rule, &error);
            if (dbus_error_is_set(&error)) {
                match_error_ = error.message != nullptr ? error.message : "add_match failed";
            }
            dbus_error_free(&error);
        }
        if (!dbus_connection_add_filter(connection_, &SignalCounter::OnMessage, this, nullptr)) {
            return;
        }
        ready_ = true;
    }
    ~SignalCounter() {
        if (connection_ != nullptr) {
            if (ready_) {
                dbus_connection_remove_filter(connection_, &SignalCounter::OnMessage, this);
            }
            dbus_connection_close(connection_);
            dbus_connection_unref(connection_);
        }
    }
    SignalCounter(const SignalCounter&) = delete;
    SignalCounter& operator=(const SignalCounter&) = delete;

    bool ready() const { return ready_; }
    const std::string& match_error() const { return match_error_; }

    struct Counts {
        int properties_changed = 0;
        int layout_updated = 0;
        int new_status = 0;
    };
    // Reads what arrives within `timeout_ms` and returns the counts so far.
    Counts Pump(int timeout_ms) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            dbus_connection_read_write_dispatch(connection_, 20);
        }
        return counts_;
    }
    void Reset() { counts_ = Counts(); }

private:
    static DBusHandlerResult OnMessage(DBusConnection*, DBusMessage* message, void* user_data) {
        auto* self = static_cast<SignalCounter*>(user_data);
        if (dbus_message_is_signal(message, "org.freedesktop.DBus.Properties",
                                   "PropertiesChanged")) {
            ++self->counts_.properties_changed;
        } else if (dbus_message_is_signal(message, "com.canonical.dbusmenu", "LayoutUpdated")) {
            ++self->counts_.layout_updated;
        } else if (dbus_message_is_signal(message, "org.kde.StatusNotifierItem", "NewStatus")) {
            ++self->counts_.new_status;
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    DBusConnection* connection_ = nullptr;
    bool ready_ = false;
    std::string match_error_;
    Counts counts_;
};

// The DBusMenu revision the item currently reports.
std::uint32_t LayoutRevision(LiveItem& item) {
    std::uint32_t revision = 0;
    const DbusCallResult result = item.Call(
        kMenuPath, kMenuInterface, "GetLayout",
        [](DbusArgWriter& args) {
            args.WriteInt32(0);
            args.WriteInt32(0);
            args.WriteStringArray({});
        },
        [&revision](DbusArgReader& reply) { reply.ReadUInt32(revision); });
    INFO(Describe(result));
    REQUIRE(result.ok);
    return revision;
}

}  // namespace

TEST_CASE("tray live: the item answers from a complete snapshot the moment it is attached") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    // The tracker is already in a state a host would have to see: an error
    // latched while dictation is paused.
    LiveItem item(false);
    item.tracker.OnDegraded();
    // No wait for the worker anywhere below: the very first replies are read.
    REQUIRE(item.Attach(false));

    std::string status;
    std::string title;
    REQUIRE(item.Get("Status", status).ok);
    CHECK(status == "NeedsAttention");
    REQUIRE(item.Get("Title", title).ok);
    CHECK(title == "Local WisperFlow");
    const DbusCallResult tooltip = item.Call(
        kItemPath, kPropertiesInterface, "Get",
        [](DbusArgWriter& args) {
            args.WriteString(kItemInterface);
            args.WriteString("ToolTip");
        },
        [](DbusArgReader& reply) {
            // (sa(iiay)ss): the icon name and the two strings must be set.
            std::string icon;
            std::string tooltip_title;
            std::string state;
            reply.ReadVariant([&](DbusArgReader& v) {
                v.ReadStruct([&](DbusArgReader& fields) {
                    fields.ReadString(icon);
                    fields.ReadArray([](DbusArgReader&) {});
                    fields.ReadString(tooltip_title);
                    fields.ReadString(state);
                });
            });
            CHECK(icon == "audio-input-microphone");
            CHECK(tooltip_title == "Local WisperFlow");
            CHECK(state == "error");
        });
    INFO(Describe(tooltip));
    REQUIRE(tooltip.ok);
    CHECK(LayoutRevision(item) == 1);
    std::string label;
    const DbusCallResult row = item.Call(
        kMenuPath, kMenuInterface, "GetProperty",
        [](DbusArgWriter& args) {
            args.WriteInt32(1);
            args.WriteString("label");
        },
        [&label](DbusArgReader& reply) {
            reply.ReadVariant([&label](DbusArgReader& v) { v.ReadString(label); });
        });
    INFO(Describe(row));
    REQUIRE(row.ok);
    CHECK(label == "Status: error");
}

TEST_CASE("tray live: a snapshot that changes nothing visible emits no signal and keeps the "
          "revision") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    SignalCounter signals(lwf::dbus::ResolveSessionBusAddress());
    INFO(signals.match_error());
    REQUIRE(signals.ready());
    LiveItem item;
    REQUIRE(item.Attach());
    // Let whatever the attach and its first publish emitted arrive before
    // the counting starts.
    signals.Pump(300);
    signals.Reset();
    const std::uint32_t attached_revision = LayoutRevision(item);

    // A visible change (idle -> error) is signalled on every channel.
    item.tracker.OnError(ErrorCode::SttFailed);
    REQUIRE(item.tray.WaitUntilIdleFor(2000));
    auto counts = signals.Pump(300);
    CHECK(counts.properties_changed >= 1);
    CHECK(counts.layout_updated >= 1);
    CHECK(counts.new_status >= 1);
    const std::uint32_t error_revision = LayoutRevision(item);
    CHECK(error_revision == attached_revision + 1);

    // A change the view does not render (the error's reason, Error -> Error):
    // the tracker delivers a new snapshot and the worker publishes it, yet
    // nothing is emitted and the revision stays.
    signals.Reset();
    item.tracker.OnError(ErrorCode::MicLost);
    REQUIRE(item.tray.WaitUntilIdleFor(2000));
    counts = signals.Pump(300);
    CHECK(counts.properties_changed == 0);
    CHECK(counts.layout_updated == 0);
    CHECK(counts.new_status == 0);
    CHECK(LayoutRevision(item) == error_revision);
}


TEST_CASE("tray live: WindowId, AttentionMovieName and the menu node type read back with their spec types") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());

    // WindowId is an int32 (0: the item owns no window).
    std::int32_t window_id = -1;
    const DbusCallResult window = item.Call(
        kItemPath, kPropertiesInterface, "Get",
        [](DbusArgWriter& args) {
            args.WriteString(kItemInterface);
            args.WriteString("WindowId");
        },
        [&window_id](DbusArgReader& reply) {
            reply.ReadVariant([&window_id](DbusArgReader& v) {
                CHECK(v.ArgType() == DBUS_TYPE_INT32);
                v.ReadInt32(window_id);
            });
        });
    INFO(Describe(window));
    REQUIRE(window.ok);
    CHECK(window_id == 0);

    // AttentionMovieName is a string (empty: there is no animated icon).
    std::string movie("untouched");
    const DbusCallResult attention = item.Call(
        kItemPath, kPropertiesInterface, "Get",
        [](DbusArgWriter& args) {
            args.WriteString(kItemInterface);
            args.WriteString("AttentionMovieName");
        },
        [&movie](DbusArgReader& reply) {
            reply.ReadVariant([&movie](DbusArgReader& v) {
                CHECK(v.ArgType() == DBUS_TYPE_STRING);
                v.ReadString(movie);
            });
        });
    INFO(Describe(attention));
    REQUIRE(attention.ok);
    CHECK(movie.empty());

    // Every layout node, the root included, is a "standard" item.
    for (std::int32_t id : {0, 1, 2, 3}) {
        INFO("id " << id);
        std::string type;
        const DbusCallResult node = item.Call(
            kMenuPath, kMenuInterface, "GetProperty",
            [id](DbusArgWriter& args) {
                args.WriteInt32(id);
                args.WriteString("type");
            },
            [&type](DbusArgReader& reply) {
                reply.ReadVariant([&type](DbusArgReader& v) { v.ReadString(type); });
            });
        INFO(Describe(node));
        REQUIRE(node.ok);
        CHECK(type == "standard");
    }
}

TEST_CASE("tray live: the rendered pause row reads Paused, ticked exactly while dictation is paused") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());

    // The pause row as a host renders it: the label and the toggle state,
    // read one property at a time.
    const auto pause_row = [&]() {
        std::string label;
        std::int32_t toggle = -1;
        const DbusCallResult label_call = item.Call(
            kMenuPath, kMenuInterface, "GetProperty",
            [](DbusArgWriter& args) {
                args.WriteInt32(lwf::tray::kMenuIdTogglePause);
                args.WriteString("label");
            },
            [&label](DbusArgReader& reply) {
                reply.ReadVariant([&label](DbusArgReader& v) { v.ReadString(label); });
            });
        INFO(Describe(label_call));
        REQUIRE(label_call.ok);
        const DbusCallResult toggle_call = item.Call(
            kMenuPath, kMenuInterface, "GetProperty",
            [](DbusArgWriter& args) {
                args.WriteInt32(lwf::tray::kMenuIdTogglePause);
                args.WriteString("toggle-state");
            },
            [&toggle](DbusArgReader& reply) {
                reply.ReadVariant([&toggle](DbusArgReader& v) { v.ReadInt32(toggle); });
            });
        INFO(Describe(toggle_call));
        REQUIRE(toggle_call.ok);
        return std::make_pair(label, toggle);
    };

    // Dictation enabled: the row is unticked.
    {
        const auto [label, toggle] = pause_row();
        CHECK(label == "Paused");
        CHECK(toggle == 0);
    }
    // Paused: the same row, ticked. (The previous rendering, a ticked
    // "Resume dictation", read as the opposite of the truth.)
    item.tracker.SetDictationEnabled(false);
    REQUIRE(item.tray.WaitUntilIdleFor(2000));
    {
        const auto [label, toggle] = pause_row();
        CHECK(label == "Paused");
        CHECK(toggle == 1);
    }

    // The whole layout agrees: one row per id, with its values as text.
    std::map<std::int32_t, std::map<std::string, std::string>> rows;
    const DbusCallResult layout = item.Call(
        kMenuPath, kMenuInterface, "GetLayout",
        [](DbusArgWriter& args) {
            args.WriteInt32(0);
            args.WriteInt32(-1);
            args.WriteStringArray({});
        },
        [&rows](DbusArgReader& reply) {
            reply.Skip();  // the revision
            reply.ReadStruct([&rows](DbusArgReader& root) {
                std::int32_t root_id = 0;
                root.ReadInt32(root_id);
                const auto read_properties = [](std::map<std::string, std::string>& into) {
                    return [&into](DbusArgReader& properties) {
                        while (!properties.AtEnd() && !properties.Failed()) {
                            properties.ReadDictEntry([&into](DbusArgReader& entry) {
                                std::string key;
                                entry.ReadString(key);
                                entry.ReadVariant([&into, key](DbusArgReader& value) {
                                    if (value.ArgType() == DBUS_TYPE_STRING) {
                                        value.ReadString(into[key]);
                                    } else if (value.ArgType() == DBUS_TYPE_INT32) {
                                        std::int32_t number = 0;
                                        value.ReadInt32(number);
                                        into[key] = std::to_string(number);
                                    } else if (value.ArgType() == DBUS_TYPE_BOOLEAN) {
                                        bool flag = false;
                                        value.ReadBoolean(flag);
                                        into[key] = flag ? "true" : "false";
                                    } else {
                                        value.Skip();
                                    }
                                });
                            });
                        }
                    };
                };
                root.ReadArray(read_properties(rows[root_id]));
                root.ReadArray([&rows, read_properties](DbusArgReader& children) {
                    while (!children.AtEnd() && !children.Failed()) {
                        children.ReadVariant([&](DbusArgReader& node) {
                            node.ReadStruct([&](DbusArgReader& fields) {
                                std::int32_t id = 0;
                                fields.ReadInt32(id);
                                rows[id];  // present even with no property read
                                fields.ReadArray(read_properties(rows[id]));
                                fields.ReadArray([](DbusArgReader&) {});
                            });
                        });
                    }
                });
            });
        });
    INFO(Describe(layout));
    REQUIRE(layout.ok);
    REQUIRE(rows.count(lwf::tray::kMenuIdTogglePause) != 0);
    CHECK(rows.at(lwf::tray::kMenuIdTogglePause).at("label") == "Paused");
    CHECK(rows.at(lwf::tray::kMenuIdTogglePause).at("toggle-state") == "1");
    CHECK(rows.at(lwf::tray::kMenuIdTogglePause).at("type") == "standard");
    CHECK(rows.at(lwf::tray::kMenuIdStatus).at("label") == "Status: paused");
}

namespace {

const char kInvalidArgs[] = "org.freedesktop.DBus.Error.InvalidArgs";

// A call with the wrong type in one argument: what the handler must refuse.
struct WrongTypeCall {
    const char* what;
    const char* path;
    const char* interface;
    const char* member;
    void (*append)(DbusArgWriter&);
};

const WrongTypeCall kWrongTypeCalls[] = {
    {"Activate with one coordinate", kItemPath, kItemInterface, "Activate",
     [](DbusArgWriter& a) { a.WriteInt32(0); }},
    {"Activate with string coordinates", kItemPath, kItemInterface, "Activate",
     [](DbusArgWriter& a) {
         a.WriteString("0");
         a.WriteString("0");
     }},
    {"SecondaryActivate with one coordinate", kItemPath, kItemInterface, "SecondaryActivate",
     [](DbusArgWriter& a) { a.WriteInt32(0); }},
    {"Scroll without the orientation", kItemPath, kItemInterface, "Scroll",
     [](DbusArgWriter& a) { a.WriteInt32(1); }},
    {"Scroll with an int32 orientation", kItemPath, kItemInterface, "Scroll",
     [](DbusArgWriter& a) {
         a.WriteInt32(1);
         a.WriteInt32(0);
     }},
    {"ContextMenuEvent with one coordinate", kItemPath, kItemInterface, "ContextMenuEvent",
     [](DbusArgWriter& a) { a.WriteInt32(0); }},
    {"Get with an int32 interface", kItemPath, kPropertiesInterface, "Get",
     [](DbusArgWriter& a) {
         a.WriteInt32(0);
         a.WriteString("Status");
     }},
    {"Get without the property name", kItemPath, kPropertiesInterface, "Get",
     [](DbusArgWriter& a) { a.WriteString(kItemInterface); }},
    {"Set without the value", kItemPath, kPropertiesInterface, "Set",
     [](DbusArgWriter& a) {
         a.WriteString(kItemInterface);
         a.WriteString("Status");
     }},
    {"Set with a bare value instead of a variant", kItemPath, kPropertiesInterface, "Set",
     [](DbusArgWriter& a) {
         a.WriteString(kItemInterface);
         a.WriteString("Status");
         a.WriteString("Passive");
     }},
    {"GetAll without an argument", kItemPath, kPropertiesInterface, "GetAll",
     [](DbusArgWriter&) {}},
    {"GetAll with an int32 interface", kItemPath, kPropertiesInterface, "GetAll",
     [](DbusArgWriter& a) { a.WriteInt32(0); }},
    {"GetLayout with a string parent id", kMenuPath, kMenuInterface, "GetLayout",
     [](DbusArgWriter& a) {
         a.WriteString("0");
         a.WriteInt32(-1);
         a.WriteStringArray({});
     }},
    {"GetLayout with an int32 name list", kMenuPath, kMenuInterface, "GetLayout",
     [](DbusArgWriter& a) {
         a.WriteInt32(0);
         a.WriteInt32(-1);
         a.WriteInt32(0);
     }},
    {"GetLayout with an ai name list", kMenuPath, kMenuInterface, "GetLayout",
     [](DbusArgWriter& a) {
         a.WriteInt32(0);
         a.WriteInt32(-1);
         a.WriteArray("i", [](DbusArgWriter&) {});
     }},
    {"GetGroupProperties with an as id list", kMenuPath, kMenuInterface, "GetGroupProperties",
     [](DbusArgWriter& a) {
         a.WriteArray("s", [](DbusArgWriter&) {});
         a.WriteStringArray({});
     }},
    {"GetGroupProperties with an empty untyped array", kMenuPath, kMenuInterface,
     "GetGroupProperties",
     [](DbusArgWriter& a) {
         a.WriteArray("i", [](DbusArgWriter&) {});
         a.WriteArray("ai", [](DbusArgWriter&) {});
     }},
    {"GetProperty with a string id", kMenuPath, kMenuInterface, "GetProperty",
     [](DbusArgWriter& a) {
         a.WriteString("1");
         a.WriteString("label");
     }},
    {"GetProperty with an int32 name", kMenuPath, kMenuInterface, "GetProperty",
     [](DbusArgWriter& a) {
         a.WriteInt32(1);
         a.WriteInt32(0);
     }},
    {"Event with an int32 event id", kMenuPath, kMenuInterface, "Event",
     [](DbusArgWriter& a) {
         a.WriteInt32(2);
         a.WriteInt32(0);
         a.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString(""); });
         a.WriteUInt32(0);
     }},
    {"Event with an array instead of the variant", kMenuPath, kMenuInterface, "Event",
     [](DbusArgWriter& a) {
         a.WriteInt32(2);
         a.WriteString("clicked");
         a.WriteArray("s", [](DbusArgWriter&) {});
         a.WriteUInt32(0);
     }},
    {"Event without the timestamp", kMenuPath, kMenuInterface, "Event",
     [](DbusArgWriter& a) {
         a.WriteInt32(2);
         a.WriteString("clicked");
         a.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString(""); });
     }},
    {"Event with an int32 timestamp", kMenuPath, kMenuInterface, "Event",
     [](DbusArgWriter& a) {
         a.WriteInt32(2);
         a.WriteString("clicked");
         a.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString(""); });
         a.WriteInt32(0);
     }},
    {"AboutToShow with a string id", kMenuPath, kMenuInterface, "AboutToShow",
     [](DbusArgWriter& a) { a.WriteString("0"); }},
    {"AboutToShow without an argument", kMenuPath, kMenuInterface, "AboutToShow",
     [](DbusArgWriter&) {}},
    {"AboutToShowGroup with an as id list", kMenuPath, kMenuInterface, "AboutToShowGroup",
     [](DbusArgWriter& a) { a.WriteArray("s", [](DbusArgWriter&) {}); }},
    {"AboutToShowGroup with a bare id", kMenuPath, kMenuInterface, "AboutToShowGroup",
     [](DbusArgWriter& a) { a.WriteInt32(0); }},
};

}  // namespace

TEST_CASE("tray live: a wrong-type argument on any exported method is InvalidArgs and runs "
          "nothing") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());

    for (const WrongTypeCall& call : kWrongTypeCalls) {
        INFO(call.what);
        item.toggled.store(false);
        item.settings.store(false);
        const DbusCallResult result = item.Call(call.path, call.interface, call.member, call.append);
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == kInvalidArgs);
        CHECK_FALSE(item.toggled.load());
        CHECK_FALSE(item.settings.load());
    }

    // The item still answers after every refused call.
    std::string status;
    REQUIRE(item.Get("Status", status).ok);
    CHECK(status == "Passive");
}

TEST_CASE("tray live: unknown ids, properties and interfaces answer with the named error") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());
    const DbusCallResult layout = item.Call(
        kMenuPath, kMenuInterface, "GetLayout",
        [](DbusArgWriter& args) {
            args.WriteInt32(99);
            args.WriteInt32(-1);
            args.WriteStringArray({});
        });
    INFO(Describe(layout));
    CHECK_FALSE(layout.ok);
    CHECK(layout.error_name == kInvalidArgs);
    for (std::int32_t id : {-1, 99, 2147483647}) {
        INFO("id " << id);
        const DbusCallResult property = item.Call(
            kMenuPath, kMenuInterface, "GetProperty",
            [id](DbusArgWriter& args) {
                args.WriteInt32(id);
                args.WriteString("label");
            });
        CHECK_FALSE(property.ok);
        CHECK(property.error_name == kInvalidArgs);
        const DbusCallResult about = item.Call(
            kMenuPath, kMenuInterface, "AboutToShow",
            [id](DbusArgWriter& args) { args.WriteInt32(id); });
        CHECK_FALSE(about.ok);
        CHECK(about.error_name == kInvalidArgs);
    }
    // A known id with an unknown menu property.
    const DbusCallResult no_menu_property = item.Call(
        kMenuPath, kMenuInterface, "GetProperty",
        [](DbusArgWriter& args) {
            args.WriteInt32(1);
            args.WriteString("nope");
        });
    INFO(Describe(no_menu_property));
    CHECK_FALSE(no_menu_property.ok);
    CHECK(no_menu_property.error_name == kInvalidArgs);

    // The item's own properties.
    const DbusCallResult no_property = item.Call(
        kItemPath, kPropertiesInterface, "Get",
        [](DbusArgWriter& args) {
            args.WriteString(kItemInterface);
            args.WriteString("NoSuchProperty");
        });
    INFO(Describe(no_property));
    CHECK_FALSE(no_property.ok);
    CHECK(no_property.error_name == "org.freedesktop.DBus.Error.UnknownProperty");
    const DbusCallResult no_interface = item.Call(
        kItemPath, kPropertiesInterface, "Get",
        [](DbusArgWriter& args) {
            args.WriteString("org.example.Other");
            args.WriteString("Status");
        });
    INFO(Describe(no_interface));
    CHECK_FALSE(no_interface.ok);
    CHECK(no_interface.error_name == "org.freedesktop.DBus.Error.UnknownInterface");

    // An Event on an unknown id is accepted and runs nothing (the action
    // routing of the menu, unchanged by the error reports above).
    item.toggled.store(false);
    item.settings.store(false);
    const DbusCallResult event = item.Call(
        kMenuPath, kMenuInterface, "Event",
        [](DbusArgWriter& args) {
            args.WriteInt32(99);
            args.WriteString("clicked");
            args.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString(""); });
            args.WriteUInt32(0);
        });
    INFO(Describe(event));
    REQUIRE(event.ok);
    CHECK_FALSE(item.toggled.load());
    CHECK_FALSE(item.settings.load());
}

TEST_CASE("tray live: Set is refused as read-only for a known property and as unknown for any other") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());
    const auto set = [&](const std::string& name) {
        return item.Call(
            kItemPath, kPropertiesInterface, "Set",
            [&name](DbusArgWriter& args) {
                args.WriteString(kItemInterface);
                args.WriteString(name);
                args.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString("Passive"); });
            });
    };
    // Every property of the item is read-only.
    for (const char* name : {"Category", "Id", "Title", "Status", "WindowId", "IconName",
                             "IconPixmap", "AttentionIconName", "AttentionIconPixmap",
                             "AttentionMovieName", "OverlayIconName", "OverlayIconPixmap",
                             "ToolTip", "ItemIsMenu", "Menu"}) {
        INFO(name);
        const DbusCallResult result = set(name);
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == "org.freedesktop.DBus.Error.PropertyReadOnly");
    }
    // A property the item does not have is unknown, not read-only.
    const DbusCallResult unknown = set("NoSuchProperty");
    INFO(Describe(unknown));
    CHECK_FALSE(unknown.ok);
    CHECK(unknown.error_name == "org.freedesktop.DBus.Error.UnknownProperty");
    // An interface the object does not implement is unknown too.
    const DbusCallResult no_interface = item.Call(
        kItemPath, kPropertiesInterface, "Set",
        [](DbusArgWriter& args) {
            args.WriteString("org.example.Other");
            args.WriteString("Status");
            args.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString("Passive"); });
        });
    INFO(Describe(no_interface));
    CHECK_FALSE(no_interface.ok);
    CHECK(no_interface.error_name == "org.freedesktop.DBus.Error.UnknownInterface");
    // Nothing changed.
    std::string status;
    REQUIRE(item.Get("Status", status).ok);
    CHECK(status == "Passive");
}

TEST_CASE("tray live: Scroll and ContextMenuEvent answer with an empty body and run nothing") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());
    std::string signature = "unread";
    const DbusCallResult scroll = item.Call(
        kItemPath, kItemInterface, "Scroll",
        [](DbusArgWriter& args) {
            args.WriteInt32(-3);
            args.WriteString("horizontal");
        },
        [&signature](DbusArgReader& reply) { signature = reply.Signature(); });
    INFO(Describe(scroll));
    REQUIRE(scroll.ok);
    CHECK(signature.empty());
    signature = "unread";
    const DbusCallResult menu = item.Call(
        kItemPath, kItemInterface, "ContextMenuEvent",
        [](DbusArgWriter& args) {
            args.WriteInt32(12);
            args.WriteInt32(34);
        },
        [&signature](DbusArgReader& reply) { signature = reply.Signature(); });
    INFO(Describe(menu));
    REQUIRE(menu.ok);
    CHECK(signature.empty());
    CHECK_FALSE(item.toggled.load());
    CHECK_FALSE(item.settings.load());
}

TEST_CASE("tray live: an oversized string argument is refused before it is copied and the item "
          "answers on") {
    if (NoSessionBus()) {
        MESSAGE("skipped: no session bus (run under dbus-run-session)");
        return;
    }
    LiveItem item;
    REQUIRE(item.Attach());
    // One past the bound, and a size the reviewer's probe aimed at (1 MiB).
    const std::string big(lwf::tray::kMaxNameBytes + 1, 'a');
    const std::string huge(1024 * 1024, 'b');
    for (const std::string* text : {&big, &huge}) {
        INFO("length " << text->size());
        const DbusCallResult get = item.Call(
            kItemPath, kPropertiesInterface, "Get",
            [text](DbusArgWriter& args) {
                args.WriteString(*text);
                args.WriteString("Status");
            });
        CHECK_FALSE(get.ok);
        CHECK(get.error_name == kInvalidArgs);
        const DbusCallResult name = item.Call(
            kItemPath, kPropertiesInterface, "Get",
            [text](DbusArgWriter& args) {
                args.WriteString(kItemInterface);
                args.WriteString(*text);
            });
        CHECK_FALSE(name.ok);
        CHECK(name.error_name == kInvalidArgs);
        const DbusCallResult all = item.Call(
            kItemPath, kPropertiesInterface, "GetAll",
            [text](DbusArgWriter& args) { args.WriteString(*text); });
        CHECK_FALSE(all.ok);
        CHECK(all.error_name == kInvalidArgs);
        const DbusCallResult property = item.Call(
            kMenuPath, kMenuInterface, "GetProperty",
            [text](DbusArgWriter& args) {
                args.WriteInt32(1);
                args.WriteString(*text);
            });
        CHECK_FALSE(property.ok);
        CHECK(property.error_name == kInvalidArgs);
        item.toggled.store(false);
        item.settings.store(false);
        const DbusCallResult event = item.Call(
            kMenuPath, kMenuInterface, "Event",
            [text](DbusArgWriter& args) {
                args.WriteInt32(2);
                args.WriteString(*text);
                args.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString(""); });
                args.WriteUInt32(0);
            });
        CHECK_FALSE(event.ok);
        CHECK(event.error_name == kInvalidArgs);
        CHECK_FALSE(item.toggled.load());
        CHECK_FALSE(item.settings.load());
        const DbusCallResult scroll = item.Call(
            kItemPath, kItemInterface, "Scroll",
            [text](DbusArgWriter& args) {
                args.WriteInt32(1);
                args.WriteString(*text);
            });
        CHECK_FALSE(scroll.ok);
        CHECK(scroll.error_name == kInvalidArgs);
        // The bound itself is a valid (if unknown) name: it is read, then
        // answered on its merits.
        std::string value;
        const DbusCallResult at_bound = item.Call(
            kItemPath, kPropertiesInterface, "Get",
            [](DbusArgWriter& args) {
                args.WriteString(kItemInterface);
                args.WriteString(std::string(lwf::tray::kMaxNameBytes, 'c'));
            });
        CHECK_FALSE(at_bound.ok);
        CHECK(at_bound.error_name == "org.freedesktop.DBus.Error.UnknownProperty");
    }
    // The item still answers after every oversized call.
    std::string status;
    REQUIRE(item.Get("Status", status).ok);
    CHECK(status == "Passive");
}
