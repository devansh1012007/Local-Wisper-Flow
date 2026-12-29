#include "os/LinuxTray.h"

#include "core/Log.h"
#include "os/LinuxDbus.h"

#include <algorithm>
#include <chrono>
#include <unistd.h>

#include <utility>
#include <vector>

namespace lwf::tray {

namespace {

constexpr char kItemInterface[] = "org.kde.StatusNotifierItem";
constexpr char kItemPath[] = "/StatusNotifierItem";
constexpr char kWatcherService[] = "org.kde.StatusNotifierWatcher";
constexpr char kWatcherPath[] = "/StatusNotifierWatcher";
constexpr char kMenuPath[] = "/MenuBar";
constexpr char kMenuInterface[] = "com.canonical.dbusmenu";
constexpr char kPropertiesInterface[] = "org.freedesktop.DBus.Properties";
constexpr char kPropertyReadOnlyError[] = "org.freedesktop.DBus.Error.PropertyReadOnly";
constexpr char kRegisteredLine[] = "tray: StatusNotifierItem registered";

// Snapshots are complete states, so a backlog can only mean the worker is
// slower than the daemon changes state; the oldest are dropped and the newest
// is always kept. The queue is therefore bounded by this many entries.
constexpr std::size_t kMaxQueuedSnapshots = 8;

using lwf::dbus::DbusArgReader;
using lwf::dbus::DbusArgWriter;
using lwf::dbus::DbusMethodHandler;
using lwf::dbus::DbusMethodResult;

template <typename Fill>
void AddVariant(DbusArgWriter& dict, const std::string& key, const char* signature, Fill fill) {
    dict.WriteDictEntry([&](DbusArgWriter& entry) {
        entry.WriteString(key);
        entry.WriteVariant(signature, fill);
    });
}

void AddString(DbusArgWriter& dict, const std::string& key, const std::string& value) {
    AddVariant(dict, key, "s", [value](DbusArgWriter& v) { v.WriteString(value); });
}

void AddBool(DbusArgWriter& dict, const std::string& key, bool value) {
    AddVariant(dict, key, "b", [value](DbusArgWriter& v) { v.WriteBoolean(value); });
}

void AddInt32(DbusArgWriter& dict, const std::string& key, std::int32_t value) {
    AddVariant(dict, key, "i", [value](DbusArgWriter& v) { v.WriteInt32(value); });
}

void AddMenuValue(DbusArgWriter& dict, const std::string& key, const MenuValue& value) {
    switch (value.kind) {
        case MenuValue::Kind::Bool:
            AddBool(dict, key, value.boolean);
            break;
        case MenuValue::Kind::Int32:
            AddInt32(dict, key, value.integer);
            break;
        case MenuValue::Kind::String:
            AddString(dict, key, value.text);
            break;
    }
}

void WriteEmptyPixmapArray(DbusArgWriter& writer) {
    // a(iiay) with no element: the item carries a themed icon name only.
    writer.WriteArray("(iiay)", [](DbusArgWriter&) {});
}

// ToolTip is the specification's struct (s, a(iiay), s, s).
void WriteToolTip(DbusArgWriter& variant, const SniProperties& props) {
    variant.WriteStruct([&](DbusArgWriter& fields) {
        fields.WriteString(props.tooltip_icon_name);
        WriteEmptyPixmapArray(fields);
        fields.WriteString(props.tooltip_title);
        fields.WriteString(props.tooltip_description);
    });
}

// One org.kde.StatusNotifierItem property as the variant Properties.Get
// returns. False for a name the specification does not define.
bool WriteSniProperty(DbusArgWriter& writer, const std::string& name, const SniProperties& props) {
    if (name == "Category" || name == "Id" || name == "Title" || name == "Status" ||
        name == "IconName" || name == "AttentionIconName" || name == "OverlayIconName") {
        std::string value;
        if (name == "Category") {
            value = props.category;
        } else if (name == "Id") {
            value = props.id;
        } else if (name == "Title") {
            value = props.title;
        } else if (name == "Status") {
            value = props.status;
        } else if (name == "IconName") {
            value = props.icon_name;
        } else if (name == "AttentionIconName") {
            value = props.attention_icon_name;
        } else {
            value = props.overlay_icon_name;
        }
        const std::string copy = value;
        writer.WriteVariant("s", [copy](DbusArgWriter& v) { v.WriteString(copy); });
        return true;
    }
    if (name == "AttentionMovieName") {
        writer.WriteVariant("s", [&props](DbusArgWriter& v) {
            v.WriteString(props.attention_movie_name);
        });
        return true;
    }
    if (name == "WindowId") {
        writer.WriteVariant("i", [&props](DbusArgWriter& v) { v.WriteInt32(props.window_id); });
        return true;
    }
    if (name == "IconPixmap" || name == "AttentionIconPixmap" || name == "OverlayIconPixmap") {
        writer.WriteVariant("a(iiay)", [](DbusArgWriter& v) { WriteEmptyPixmapArray(v); });
        return true;
    }
    if (name == "ToolTip") {
        writer.WriteVariant("(sa(iiay)ss)",
                            [&props](DbusArgWriter& v) { WriteToolTip(v, props); });
        return true;
    }
    if (name == "ItemIsMenu") {
        writer.WriteVariant("b",
                            [props](DbusArgWriter& v) { v.WriteBoolean(props.item_is_menu); });
        return true;
    }
    if (name == "Menu") {
        writer.WriteVariant("o", [&props](DbusArgWriter& v) { v.WriteObjectPath(props.menu); });
        return true;
    }
    return false;
}

// Every property the specification defines on the item, in its order.
constexpr const char* kSniPropertyNames[] = {
    "Category",
    "Id",
    "Title",
    "Status",
    "WindowId",
    "IconName",
    "IconPixmap",
    "AttentionIconName",
    "AttentionIconPixmap",
    "AttentionMovieName",
    "OverlayIconName",
    "OverlayIconPixmap",
    "ToolTip",
    "ItemIsMenu",
    "Menu",
};

bool IsSniProperty(const std::string& name) {
    for (const char* known : kSniPropertyNames) {
        if (name == known) {
            return true;
        }
    }
    return false;
}

// The whole property set as Properties.GetAll returns it: a{sv}, so every
// value sits in a dict entry under its name (WriteSniProperty alone is the
// bare variant Properties.Get answers with).
void WriteAllSniProperties(DbusArgWriter& dict, const SniProperties& props) {
    for (const char* name : kSniPropertyNames) {
        dict.WriteDictEntry([&](DbusArgWriter& entry) {
            entry.WriteString(name);
            WriteSniProperty(entry, name, props);
        });
    }
}

bool WantProperty(const std::vector<std::string>& wanted, const std::string& name) {
    return wanted.empty() ||
           std::find(wanted.begin(), wanted.end(), name) != wanted.end();
}

void WriteMenuProperties(DbusArgWriter& dict, const MenuNode& node,
                         const std::vector<std::string>& wanted) {
    for (const auto& entry : node.properties) {
        if (WantProperty(wanted, entry.first)) {
            AddMenuValue(dict, entry.first, entry.second);
        }
    }
}

// One layout node: (ia{sv}av). recursion_depth follows the DBusMenu contract:
// -1 = the whole tree, 0 = this node only, n = n more levels.
void WriteLayoutNode(DbusArgWriter& writer, const MenuNode& node, int recursion_depth,
                     const std::vector<std::string>& wanted) {
    writer.WriteStruct([&](DbusArgWriter& fields) {
        fields.WriteInt32(node.id);
        fields.WriteArray("{sv}", [&](DbusArgWriter& dict) { WriteMenuProperties(dict, node, wanted); });
        fields.WriteArray("v", [&](DbusArgWriter& children) {
            if (recursion_depth == 0) {
                return;
            }
            const int child_depth = recursion_depth < 0 ? -1 : recursion_depth - 1;
            for (const MenuNode& child : node.children) {
                children.WriteVariant("(ia{sv}av)", [&](DbusArgWriter& variant) {
                    WriteLayoutNode(variant, child, child_depth, wanted);
                });
            }
        });
    });
}

// Reads an "ai" argument holding at most `cap` entries. False when the
// argument is not an int32 array or is longer than `cap`: the surplus is
// counted, never stored, so the allocation follows the cap and not the
// caller's array length (the handlers answer InvalidArgs for both).
bool ReadBoundedInt32Array(DbusArgReader& reader, std::size_t cap,
                            std::vector<std::int32_t>& values) {
    if (reader.Signature() != "ai") {
        return false;
    }
    bool too_long = false;
    const bool read = reader.ReadArray([&](DbusArgReader& array) {
        while (!array.AtEnd()) {
            if (values.size() >= cap) {
                too_long = true;
                return;
            }
            std::int32_t value = 0;
            if (!array.ReadInt32(value)) {
                return;  // the wrapper logged the mismatch
            }
            values.push_back(value);
        }
    });
    return read && !too_long;
}

// The same for an "as" argument; each entry is also bounded in length.
bool ReadBoundedStringArray(DbusArgReader& reader, std::size_t cap,
                            std::vector<std::string>& values) {
    if (reader.Signature() != "as") {
        return false;
    }
    bool too_long = false;
    const bool read = reader.ReadArray([&](DbusArgReader& array) {
        while (!array.AtEnd()) {
            if (values.size() >= cap) {
                too_long = true;
                return;
            }
            std::string value;
            if (!array.ReadString(value, kMaxNameBytes)) {
                return;  // the wrapper logged the cause
            }
            values.push_back(std::move(value));
        }
    });
    return read && !too_long;
}

// The caps as text, for the InvalidArgs messages.
std::string GroupBoundsText() {
    return "at most " + std::to_string(kMaxGroupIds) + " int32 ids and at most " +
           std::to_string(kMaxPropertyNames) + " property names";
}

// Every node id of the layout, root first then each subtree in order.
void CollectMenuIds(const MenuNode& node, std::vector<std::int32_t>& ids) {
    ids.push_back(node.id);
    for (const MenuNode& child : node.children) {
        CollectMenuIds(child, ids);
    }
}

}  // namespace

LinuxTray::LinuxTray() = default;

LinuxTray::~LinuxTray() {
    Stop();
}

std::string LinuxTray::ItemBusName() {
    return std::string("org.kde.StatusNotifierItem-") + std::to_string(::getpid()) + "-1";
}

bool LinuxTray::TrayHostRegistered() {
    bool registered = false;
    // An absent watcher answers with an error reply (ServiceUnknown). That is
    // the expected "no tray host" case, reported once below at Info - not as
    // a wrapper Warning on top.
    const lwf::dbus::DbusCallResult result = bus_->CallMethod(
        kWatcherService, kWatcherPath, kPropertiesInterface, "Get",
        lwf::dbus::kDefaultCallTimeoutMs,
        [&registered](DbusArgWriter& args) {
            args.WriteString(kWatcherService);
            args.WriteString("IsStatusNotifierHostRegistered");
        },
        [&registered](DbusArgReader& reply) {
            reply.ReadVariant([&registered](DbusArgReader& value) { value.ReadBoolean(registered); });
        },
        /*log_reply_error=*/false);
    if (!result.ok) {
        // The error name is the peer's text: sanitised before it reaches the log.
        LogOutcome(false, "tray: no tray host - the StatusNotifierWatcher did not answer (" +
                              lwf::dbus::SanitizeBusText(result.error_name) + "); retried after " +
                              TrayRetrySchedule::Describe() +
                              ", then a SIGHUP or the watcher's next signal retries");
        return false;
    }
    if (!registered) {
        LogOutcome(false, "tray: no tray host (IsStatusNotifierHostRegistered is false); retried "
                          "after " +
                              TrayRetrySchedule::Describe() +
                              ", then a SIGHUP or the watcher's next signal retries");
        return false;
    }
    return true;
}

bool LinuxTray::RegisterWithWatcher() {
    if (bus_ == nullptr) {
        return false;
    }
    const lwf::dbus::DbusCallResult result = bus_->CallMethod(
        kWatcherService, kWatcherPath, kWatcherService, "RegisterStatusNotifierItem",
        lwf::dbus::kDefaultCallTimeoutMs,
        [](DbusArgWriter& args) { args.WriteString(kItemPath); });
    if (!result.ok) {
        // Error name and message are the watcher's text: sanitised so a
        // hostile or buggy watcher cannot forge log lines.
        LogOutcome(true, "tray: RegisterStatusNotifierItem failed: " +
                             lwf::dbus::SanitizeBusText(result.error_name) + ": " +
                             lwf::dbus::SanitizeBusText(result.error_message));
        return false;
    }
    return true;
}

void LinuxTray::SetWatcherListener(std::function<void()> listener) {
    watcher_listener_ = std::move(listener);
}

bool LinuxTray::WatchWatcher() {
    // NameOwnerChanged(name, old owner, new owner) for the watcher: an empty
    // new owner means it left the bus. The host-registered signal covers a
    // watcher that is up before its host is (the shell loads its extension
    // a moment after it owns the name).
    const auto on_owner_changed = [this](DbusArgReader& args) {
        std::string name;
        std::string old_owner;
        std::string new_owner;
        if (!args.ReadString(name) || !args.ReadString(old_owner) || !args.ReadString(new_owner)) {
            return;
        }
        // The match rule already filters on the name; this is the second check.
        if (name == kWatcherService) {
            OnWatcherPresence(!new_owner.empty());
        }
    };
    const auto on_host_registered = [this](DbusArgReader&) { OnHostRegistered(); };
    // SECURITY: both subscriptions name their sender, so only the bus daemon's
    // own NameOwnerChanged and the watcher's own signal reach the handlers
    // (the wrapper checks the sender of every delivered message as well).
    return bus_->AddMatch("org.freedesktop.DBus", "NameOwnerChanged", on_owner_changed,
                          kWatcherService, "org.freedesktop.DBus") &&
           bus_->AddMatch(kWatcherService, "StatusNotifierHostRegistered", on_host_registered,
                          std::string(), kWatcherService);
}

void LinuxTray::OnWatcherPresence(bool present) {
    watcher_present_.store(present);
    ++watcher_owner_changes_;
    if (watcher_listener_) {
        watcher_listener_();
    }
}

void LinuxTray::OnHostRegistered() {
    // Only the watcher sends this signal (the wrapper checked its sender), so
    // the watcher is on the bus.
    watcher_present_.store(true);
    ++watcher_host_signals_;
    if (watcher_listener_) {
        watcher_listener_();
    }
}

void LinuxTray::LogOutcome(bool warning, const std::string& line) {
    // A retry that fails the way the last attempt did is not a state change:
    // the owner's bounded retry and a SIGHUP must not repeat the line.
    if (line == last_outcome_) {
        return;
    }
    last_outcome_ = line;
    if (warning) {
        lwf::Log::Warning(line);
    } else {
        lwf::Log::Info(line);
    }
}

bool LinuxTray::ProbeHostAndRegister() {
    if (!TrayHostRegistered()) {
        registered_ = false;  // logged at Info by TrayHostRegistered
        return false;
    }
    watcher_present_.store(true);
    if (!RegisterWithWatcher()) {
        registered_ = false;
        return false;
    }
    registered_ = true;
    LogOutcome(false, kRegisteredLine);
    return true;
}

std::string TrayRetrySchedule::Describe() {
    std::string text;
    for (int i = 0; i < kRetryCount; ++i) {
        text += (i == kRetryCount - 1 ? " and " : (i > 0 ? ", " : ""));
        text += std::to_string(kDelaysMs[i] / 1000) + " s";
    }
    return text;
}

bool TrayRetrySchedule::RetryDue(std::chrono::steady_clock::time_point now) {
    if (fired_ >= kRetryCount) {
        return false;
    }
    if (!armed_) {
        armed_ = true;
        due_ = now + std::chrono::milliseconds(kDelaysMs[fired_]);
        return false;
    }
    if (now < due_) {
        return false;
    }
    ++fired_;
    if (fired_ < kRetryCount) {
        due_ = now + std::chrono::milliseconds(kDelaysMs[fired_]);
    }
    return true;
}

void TrayRetrySchedule::Reset() {
    fired_ = 0;
    armed_ = false;
}

bool LinuxTray::Start(TrayStateTracker& tracker, TrayActions&& actions) {
    if (tracker_ != nullptr) {
        // Already exported: only the registration can be behind. Probed again
        // on every call, not only after a watcher signal - the owner's SIGHUP
        // path and its bounded retry both come through here after a watcher
        // that did not answer in time.
        if (!registered_) {
            ProbeHostAndRegister();
        }
        return registered_;
    }
    if (bus_ == nullptr) {
        bus_ = std::make_unique<lwf::dbus::SessionBus>();
        if (!bus_->Connect()) {
            bus_.reset();
            return false;  // the wrapper logged the cause
        }
        // Subscribed before the host check: a watcher that appears between
        // the two is still announced to us.
        if (!WatchWatcher()) {
            Stop();
            return false;
        }
    }
    // Read before the probe: a change that arrives while this startup or a
    // registration is in flight stays unhandled, so the owner's next
    // HandleWatcherChange() acts on it (a watcher that restarted meanwhile
    // has not heard of this item).
    if (!TrayHostRegistered()) {
        // No tray host (logged once above). The connection stays: it is what
        // hears the watcher arrive, and the owner's next Start() - triggered
        // by the watcher listener or its bounded retry - completes the startup.
        watcher_present_.store(false);
        return false;
    }
    watcher_present_.store(true);
    if (!FinishAttach(tracker, std::move(actions))) {
        Stop();
        return false;
    }
    if (!RegisterWithWatcher()) {
        Stop();
        return false;
    }
    registered_ = true;
    watcher_owner_handled_ = watcher_owner_changes_.load();
    watcher_host_handled_ = watcher_host_signals_.load();
    LogOutcome(false, kRegisteredLine);
    return true;
}

void LinuxTray::HandleWatcherChange() {
    if (tracker_ == nullptr) {
        return;  // not attached: the owner's Start() is the reaction
    }
    const std::uint32_t owners = watcher_owner_changes_.load();
    const std::uint32_t hosts = watcher_host_signals_.load();
    const bool owner_changed = owners != watcher_owner_handled_;
    if (!owner_changed && hosts == watcher_host_handled_) {
        return;  // already handled
    }
    watcher_owner_handled_ = owners;
    watcher_host_handled_ = hosts;
    if (!watcher_present_.load()) {
        if (registered_) {
            registered_ = false;
            LogOutcome(false,
                       "tray: the StatusNotifierWatcher went away; the item stays exported and "
                       "registers again when it returns");
        }
        return;
    }
    // A watcher is on the bus. After an owner change the watcher in place now
    // has not heard of this item, registered or not: register. A host signal
    // from the watcher that already has it changes nothing; one that arrives
    // while the item is unregistered (a host that registered after the last
    // attempt found none) is the retry.
    if (registered_ && !owner_changed) {
        return;
    }
    ProbeHostAndRegister();
}

bool LinuxTray::Attach(TrayStateTracker& tracker, TrayActions&& actions) {
    if (tracker_ != nullptr) {
        return true;  // already attached (a Start() that found no host is not)
    }
    bus_ = std::make_unique<lwf::dbus::SessionBus>();
    if (!bus_->Connect()) {
        bus_.reset();
        return false;
    }
    if (!FinishAttach(tracker, std::move(actions))) {
        Stop();
        return false;
    }
    return true;
}

bool LinuxTray::FinishAttach(TrayStateTracker& tracker, TrayActions&& actions) {
    if (!actions.toggle_pause || !actions.open_settings) {
        lwf::Log::Error("tray: both menu actions must be set");
        return false;
    }
    if (!bus_->RequestName(ItemBusName())) {
        return false;  // the wrapper logged the cause
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        actions_ = std::move(actions);
    }
    tracker_ = &tracker;

    // The handlers answer from published_. Seed it from the tracker's current
    // snapshot BEFORE the first export: the item's bus name has been owned
    // since RequestName above, so a caller that polls the name (a script, a
    // host that does not use the watcher) can call Properties.Get or GetLayout
    // the moment the object exists, and must never read the default-
    // constructed view (an empty Status and Title). The sink attached below
    // hands the tracker's snapshot to the worker; when that is the same view,
    // the worker emits nothing for it.
    {
        const TraySnapshot current = tracker.Current();
        std::lock_guard<std::mutex> lock(mutex_);
        published_ = MakeTrayView(current.state, current.dictation_enabled, current.detail);
        has_published_ = true;
        revision_ = 1;
    }

    // ---- /StatusNotifierItem --------------------------------------------
    std::vector<lwf::dbus::DbusInterface> item_interfaces;
    lwf::dbus::DbusInterface item;
    item.name = kItemInterface;
    // Every method takes the coordinates the specification passes; none of
    // them is interested in them.
    const auto activation = [this](TrayAction action) {
        std::function<void()> callback;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // INVARIANT: NoOp (the status row, any other event id) runs
            // nothing; it must not fall through to an action.
            if (action == TrayAction::TogglePause) {
                callback = actions_.toggle_pause;
            } else if (action == TrayAction::OpenSettings) {
                callback = actions_.open_settings;
            }
        }
        if (callback) {
            callback();
        }
    };
    const DbusMethodHandler activate = [activation](DbusArgReader& args, DbusArgWriter&) {
        std::int32_t x = 0;
        std::int32_t y = 0;
        if (!args.ReadInt32(x) || !args.ReadInt32(y) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("Activate takes two int32 coordinates");
        }
        activation(TrayAction::OpenSettings);
        return DbusMethodResult::Ok();
    };
    item.methods.emplace("Activate", activate);
    item.methods.emplace("SecondaryActivate", [activation](DbusArgReader& args, DbusArgWriter&) {
        std::int32_t x = 0;
        std::int32_t y = 0;
        if (!args.ReadInt32(x) || !args.ReadInt32(y) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("SecondaryActivate takes two int32 coordinates");
        }
        activation(TrayAction::TogglePause);
        return DbusMethodResult::Ok();
    });
    item.methods.emplace("Scroll", [](DbusArgReader& args, DbusArgWriter&) {
        std::int32_t delta = 0;
        std::string orientation;
        if (!args.ReadInt32(delta) || !args.ReadString(orientation, kMaxNameBytes) ||
            !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("Scroll takes an int32 delta and a string "
                                                 "orientation");
        }
        return DbusMethodResult::Ok();  // nothing scrolls here
    });
    item.methods.emplace("ContextMenuEvent", [](DbusArgReader& args, DbusArgWriter&) {
        std::int32_t x = 0;
        std::int32_t y = 0;
        if (!args.ReadInt32(x) || !args.ReadInt32(y) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("ContextMenuEvent takes two int32 coordinates");
        }
        return DbusMethodResult::Ok();  // the menu is a property; no window to place
    });
    item_interfaces.push_back(std::move(item));

    lwf::dbus::DbusInterface properties;
    properties.name = kPropertiesInterface;
    properties.methods.emplace("Get", [this](DbusArgReader& args, DbusArgWriter& reply) {
        std::string interface;
        std::string name;
        if (!args.ReadString(interface, kMaxNameBytes) || !args.ReadString(name, kMaxNameBytes) ||
            !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("Get takes an interface and a property name");
        }
        if (interface != kItemInterface) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.UnknownInterface",
                                           "no such interface '" + interface + "'");
        }
        SniProperties props;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            props = MakeSniProperties(published_);
        }
        if (!WriteSniProperty(reply, name, props)) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.UnknownProperty",
                                           "no such property '" + name + "'");
        }
        return DbusMethodResult::Ok();
    });
    properties.methods.emplace("Set", [](DbusArgReader& args, DbusArgWriter&) {
        std::string interface;
        std::string name;
        // The value must be the variant the signature asks for: skipping any
        // type would accept a malformed call as a well-formed one.
        if (!args.ReadString(interface, kMaxNameBytes) || !args.ReadString(name, kMaxNameBytes) ||
            args.ArgType() != DBUS_TYPE_VARIANT || !args.Skip() || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("Set takes an interface, a property name and a "
                                                 "variant value");
        }
        if (interface != kItemInterface) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.UnknownInterface",
                                           "no such interface '" + interface + "'");
        }
        // The two refusals the Properties specification names, told apart.
        if (!IsSniProperty(name)) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.UnknownProperty",
                                           "no such property '" + name + "'");
        }
        return DbusMethodResult::Error(kPropertyReadOnlyError,
                                       "StatusNotifierItem properties are read-only");
    });
    properties.methods.emplace("GetAll", [this](DbusArgReader& args, DbusArgWriter& reply) {
        std::string interface;
        if (!args.ReadString(interface, kMaxNameBytes) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("GetAll takes an interface name");
        }
        if (interface != kItemInterface) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.UnknownInterface",
                                           "no such interface '" + interface + "'");
        }
        SniProperties props;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            props = MakeSniProperties(published_);
        }
        reply.WriteArray("{sv}", [&props](DbusArgWriter& dict) { WriteAllSniProperties(dict, props); });
        return DbusMethodResult::Ok();
    });
    item_interfaces.push_back(std::move(properties));
    if (!bus_->ExportObject(kItemPath, item_interfaces)) {
        return false;
    }
    item_exported_ = true;

    // ---- /MenuBar ---------------------------------------------------------
    lwf::dbus::DbusInterface menu;
    menu.name = kMenuInterface;
    menu.methods.emplace("GetLayout", [this](DbusArgReader& args, DbusArgWriter& reply) {
        std::int32_t parent_id = 0;
        std::int32_t recursion_depth = 0;
        std::vector<std::string> wanted;
        if (!args.ReadInt32(parent_id) || !args.ReadInt32(recursion_depth) ||
            !ReadBoundedStringArray(args, kMaxPropertyNames, wanted) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs(
                "GetLayout takes an int32 parent id, an int32 recursion depth and a string array "
                "of at most " + std::to_string(kMaxPropertyNames) + " property names");
        }
        MenuNode root;
        std::uint32_t revision = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            root = BuildMenuLayout(published_);
            revision = revision_;
        }
        const MenuNode* node = FindMenuNode(root, parent_id);
        if (node == nullptr) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.InvalidArgs",
                                           "no menu item with id " + std::to_string(parent_id));
        }
        // The reply is (revision u, layout (ia{sv}av)): WriteLayoutNode opens
        // that one struct itself.
        reply.WriteUInt32(revision);
        WriteLayoutNode(reply, *node, recursion_depth, wanted);
        return DbusMethodResult::Ok();
    });
    menu.methods.emplace("GetGroupProperties", [this](DbusArgReader& args, DbusArgWriter& reply) {
        std::vector<std::int32_t> ids;
        std::vector<std::string> wanted;
        if (!ReadBoundedInt32Array(args, kMaxGroupIds, ids) ||
            !ReadBoundedStringArray(args, kMaxPropertyNames, wanted) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("GetGroupProperties takes " + GroupBoundsText());
        }
        MenuNode root;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            root = BuildMenuLayout(published_);
        }
        // An empty id list means every item of the layout (the specification).
        if (ids.empty()) {
            CollectMenuIds(root, ids);
        }
        reply.WriteArray("(ia{sv})", [&](DbusArgWriter& group) {
            for (std::int32_t id : ids) {
                const MenuNode* node = FindMenuNode(root, id);
                if (node == nullptr) {
                    continue;
                }
                group.WriteStruct([&](DbusArgWriter& item) {
                    item.WriteInt32(node->id);
                    item.WriteArray("{sv}", [&](DbusArgWriter& dict) {
                        WriteMenuProperties(dict, *node, wanted);
                    });
                });
            }
        });
        return DbusMethodResult::Ok();
    });
    menu.methods.emplace("GetProperty", [this](DbusArgReader& args, DbusArgWriter& reply) {
        std::int32_t id = 0;
        std::string name;
        if (!args.ReadInt32(id) || !args.ReadString(name, kMaxNameBytes) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("GetProperty takes an int32 id and a property name");
        }
        MenuNode root;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            root = BuildMenuLayout(published_);
        }
        const MenuNode* node = FindMenuNode(root, id);
        const MenuValue* value = node != nullptr ? node->Find(name) : nullptr;
        if (value == nullptr) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.InvalidArgs",
                                           "no property '" + name + "' on item " +
                                               std::to_string(id));
        }
        switch (value->kind) {
            case MenuValue::Kind::Bool:
                reply.WriteVariant("b", [value](DbusArgWriter& v) { v.WriteBoolean(value->boolean); });
                break;
            case MenuValue::Kind::Int32:
                reply.WriteVariant("i", [value](DbusArgWriter& v) { v.WriteInt32(value->integer); });
                break;
            case MenuValue::Kind::String:
                reply.WriteVariant("s", [value](DbusArgWriter& v) { v.WriteString(value->text); });
                break;
        }
        return DbusMethodResult::Ok();
    });
    menu.methods.emplace("Event", [activation](DbusArgReader& args, DbusArgWriter&) {
        std::int32_t id = 0;
        std::string event_id;
        std::uint32_t timestamp = 0;
        if (!args.ReadInt32(id) || !args.ReadString(event_id, kMaxNameBytes) ||
            !args.ReadVariant([](DbusArgReader& data) { data.Skip(); }) ||
            !args.ReadUInt32(timestamp) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("Event takes an int32 id, a string event id, a "
                                                 "variant and a uint32 timestamp");
        }
        activation(ActionForMenuEvent(id, event_id));
        return DbusMethodResult::Ok();
    });
    menu.methods.emplace("AboutToShow", [this](DbusArgReader& args, DbusArgWriter& reply) {
        std::int32_t id = 0;
        if (!args.ReadInt32(id) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("AboutToShow takes one int32 id");
        }
        MenuNode root;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            root = BuildMenuLayout(published_);
        }
        if (FindMenuNode(root, id) == nullptr) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.InvalidArgs",
                                           "no menu item with id " + std::to_string(id));
        }
        reply.WriteBoolean(false);  // the layout is always current
        return DbusMethodResult::Ok();
    });
    menu.methods.emplace("AboutToShowGroup", [this](DbusArgReader& args, DbusArgWriter& reply) {
        std::vector<std::int32_t> ids;
        if (!ReadBoundedInt32Array(args, kMaxGroupIds, ids) || !args.AtEnd()) {
            return DbusMethodResult::InvalidArgs("AboutToShowGroup takes at most " +
                                                 std::to_string(kMaxGroupIds) + " int32 ids");
        }
        MenuNode root;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            root = BuildMenuLayout(published_);
        }
        // The specification's idErrors: the ids that could not be found. When
        // none could, the call itself is an error.
        std::vector<std::int32_t> unknown;
        for (std::int32_t id : ids) {
            if (FindMenuNode(root, id) == nullptr) {
                unknown.push_back(id);
            }
        }
        if (!ids.empty() && unknown.size() == ids.size()) {
            return DbusMethodResult::Error("org.freedesktop.DBus.Error.InvalidArgs",
                                           "no menu item with any of the given ids");
        }
        // updatesNeeded: empty, the layout is always current.
        reply.WriteArray("i", [](DbusArgWriter&) {});
        reply.WriteArray("i", [&unknown](DbusArgWriter& errors) {
            for (std::int32_t id : unknown) {
                errors.WriteInt32(id);
            }
        });
        return DbusMethodResult::Ok();
    });
    std::vector<lwf::dbus::DbusInterface> menu_interfaces;
    menu_interfaces.push_back(std::move(menu));
    if (!bus_->ExportObject(kMenuPath, menu_interfaces)) {
        return false;
    }
    menu_exported_ = true;

    stop_.store(false);
    disconnect_logged_.store(false);
    try {
        worker_ = std::thread([this] { RunWorker(); });
    } catch (const std::exception& e) {
        lwf::Log::Error(std::string("tray: starting the worker failed: ") + e.what());
        return false;
    }
    // A non-owning reference: this object detaches itself in Stop() before
    // it is destroyed, and the tracker outlives it (daemon declaration order).
    tracker.SetSink(std::shared_ptr<TrayStateSink>(this, [](TrayStateSink*) {}));
    return true;
}

void LinuxTray::Stop() {
    if (tracker_ != nullptr) {
        tracker_->SetSink(nullptr);
        tracker_ = nullptr;
    }
    stop_.store(true);
    worker_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    if (bus_ != nullptr) {
        // Only what FinishAttach exported: a Start() that failed before the
        // exports (no tray host, name taken) has nothing to unexport, and
        // asking would log a spurious "is not exported" warning per path.
        if (menu_exported_) {
            menu_exported_ = false;
            bus_->UnexportObject(kMenuPath);
        }
        if (item_exported_) {
            item_exported_ = false;
            bus_->UnexportObject(kItemPath);
        }
        bus_->Shutdown();
        bus_.reset();
    }
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        queue_.clear();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    actions_ = TrayActions();
    has_published_ = false;
    revision_ = 0;
    registered_ = false;
    watcher_present_.store(false);
    watcher_owner_handled_ = watcher_owner_changes_.load();
    watcher_host_handled_ = watcher_host_signals_.load();
    last_outcome_.clear();  // a stopped tray reports its next outcome afresh
}

void LinuxTray::OnTrayState(TraySnapshot snapshot) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    queue_.push_back(std::move(snapshot));
    while (queue_.size() > kMaxQueuedSnapshots) {
        queue_.pop_front();
    }
    worker_cv_.notify_all();
}

bool LinuxTray::WaitUntilIdleFor(int timeout_ms) {
    std::unique_lock<std::mutex> lock(queue_mutex_);
    return idle_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                             [this] { return queue_.empty() && busy_ == 0; });
}

void LinuxTray::RunWorker() {
    for (;;) {
        std::unique_lock<std::mutex> lock(queue_mutex_);
        worker_cv_.wait(lock, [this] { return stop_.load() || !queue_.empty(); });
        if (stop_.load()) {
            return;
        }
        TraySnapshot snapshot = std::move(queue_.front());
        queue_.pop_front();
        ++busy_;
        lock.unlock();
        Publish(MakeTrayView(snapshot.state, snapshot.dictation_enabled, snapshot.detail));
        lock.lock();
        --busy_;
        idle_cv_.notify_all();
    }
}

void LinuxTray::Publish(const TrayView& view) {
    TrayViewDiff diff;
    std::vector<int> changed_rows;
    std::uint32_t revision = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (has_published_) {
            diff = DiffTrayViews(published_, view);
            // A snapshot can differ from the published one in nothing the view
            // renders (an error's reason changes while the state stays Error).
            // Telling the host to refetch for that would be noise: no signal,
            // no new revision.
            if (!diff.status_changed && !diff.tooltip_changed && !diff.menu_changed) {
                return;
            }
        } else {
            diff.status_changed = true;
            diff.tooltip_changed = true;
            diff.menu_changed = true;
        }
        if (diff.menu_changed) {
            const MenuNode before = BuildMenuLayout(published_);
            const MenuNode after = BuildMenuLayout(view);
            for (const MenuNode& row : after.children) {
                const MenuNode* old = FindMenuNode(before, row.id);
                if (old == nullptr || !(*old == row)) {
                    changed_rows.push_back(row.id);
                }
            }
        }
        published_ = view;
        has_published_ = true;
        ++revision_;
        revision = revision_;
    }
    if (!bus_->IsConnected()) {
        if (!disconnect_logged_.exchange(true)) {
            lwf::Log::Warning("tray: the session bus connection was lost; the tray item is gone "
                              "until the daemon restarts");
        }
        return;
    }
    const SniProperties props = MakeSniProperties(view);
    // PropertiesChanged: the changed properties with their new values (the
    // icon is sent with every status change because hosts refresh the icon
    // on that signal; its value is constant).
    bus_->EmitSignal(kItemPath, kPropertiesInterface, "PropertiesChanged",
                     [&diff, &props](DbusArgWriter& body) {
                         body.WriteString(kItemInterface);
                         body.WriteArray("{sv}", [&](DbusArgWriter& changed) {
                             if (diff.status_changed) {
                                 AddString(changed, "Status", props.status);
                                 AddString(changed, "IconName", props.icon_name);
                             }
                             if (diff.tooltip_changed) {
                                 AddVariant(changed, "ToolTip", "(sa(iiay)ss)",
                                            [&props](DbusArgWriter& v) { WriteToolTip(v, props); });
                             }
                         });
                         body.WriteStringArray({});  // no invalidated properties
                     });
    // The specification's own change signals, for hosts that predate
    // PropertiesChanged support.
    if (diff.status_changed) {
        bus_->EmitSignal(kItemPath, kItemInterface, "NewStatus",
                         [&props](DbusArgWriter& body) { body.WriteString(props.status); });
    }
    if (diff.tooltip_changed) {
        bus_->EmitSignal(kItemPath, kItemInterface, "NewToolTip", nullptr);
    }
    bus_->EmitSignal(kMenuPath, kMenuInterface, "LayoutUpdated", [&revision](DbusArgWriter& body) {
        body.WriteUInt32(revision);
        body.WriteInt32(0);  // parent id: the root changed
    });
    if (!changed_rows.empty()) {
        bus_->EmitSignal(kMenuPath, kMenuInterface, "ItemsPropertiesUpdated",
                         [this, &changed_rows](DbusArgWriter& body) {
                             MenuNode root;
                             {
                                 std::lock_guard<std::mutex> lock(mutex_);
                                 root = BuildMenuLayout(published_);
                             }
                             body.WriteArray("(ia{sv})", [&](DbusArgWriter& updated) {
                                 for (int id : changed_rows) {
                                     const MenuNode* node = FindMenuNode(root, id);
                                     if (node == nullptr) {
                                         continue;
                                     }
                                     updated.WriteStruct([&](DbusArgWriter& item) {
                                         item.WriteInt32(node->id);
                                         item.WriteArray("{sv}", [&](DbusArgWriter& dict) {
                                             WriteMenuProperties(dict, *node, {});
                                         });
                                     });
                                 }
                             });
                             body.WriteArray("(ia{sv})", [](DbusArgWriter&) {});  // nothing removed
                         });
    }
}

}  // namespace lwf::tray
