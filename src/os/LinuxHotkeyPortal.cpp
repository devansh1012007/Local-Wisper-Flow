#include "os/LinuxHotkeyPortal.h"

#include "core/Log.h"
#include "os/LinuxDbus.h"

#include <dbus/dbus.h>

#include <chrono>
#include <cstring>
#include <stdexcept>
#include <unistd.h>
#include <utility>

namespace lwf::linuxplatform {
namespace {

using lwf::dbus::DbusArgReader;
using lwf::dbus::DbusArgWriter;
using lwf::dbus::DbusCallResult;
using lwf::dbus::DbusSignalInfo;
using lwf::dbus::IsValidObjectPath;
using lwf::dbus::SessionBus;

// The model pinned the specification's error names as text; prove the pins
// against libdbus's macros, which this TU includes.
constexpr bool SameText(const char* a, const char* b) {
    std::size_t i = 0;
    for (; a[i] != '\0' && b[i] != '\0'; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return a[i] == b[i];
}
static_assert(SameText(kDBusErrorUnknownMethod, DBUS_ERROR_UNKNOWN_METHOD),
              "portal model error-name pin drifted from libdbus");
static_assert(SameText(kDBusErrorUnknownInterface, DBUS_ERROR_UNKNOWN_INTERFACE),
              "portal model error-name pin drifted from libdbus");
static_assert(SameText(kDBusErrorUnknownObject, DBUS_ERROR_UNKNOWN_OBJECT),
              "portal model error-name pin drifted from libdbus");

// CreateSession involves no user interaction; this only bounds a hung backend.
constexpr std::int64_t kCreateSessionTimeoutMs = 30'000;
// BindShortcuts typically shows the user a dialog; they may be away when it
// appears. Ten minutes, then the request is closed and the backend gives up.
constexpr std::int64_t kBindTimeoutMs = 600'000;
// Every method round trip (the wrapper's own default).
constexpr int kPortalCallTimeoutMs = 2000;
constexpr int kTickMs = 100;
// Responses are kept by request path; a portal that answers requests we no
// longer wait for can fill at most this many entries (oldest dropped first).
constexpr std::size_t kMaxInboxEntries = 8;
// SECURITY: a peer chooses the strings and list lengths we parse; both are
// bounded before anything is stored for them (the daemon binds at most five
// shortcuts - one per role).
constexpr std::size_t kMaxResponseShortcuts = 16;
constexpr std::size_t kMaxPortalTextBytes = 256;

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

enum class Stage { NeedSession, WaitCreate, NeedBind, WaitBind, Bound };

}  // namespace

struct LinuxHotkeyPortal::Impl {
    std::unique_ptr<SessionBus> bus;  // owned by the worker between Connect and Shutdown

    std::mutex state_mutex;  // guards everything below in this block
    std::vector<Binding> bindings;
    HotkeyTracker tracker;
    std::vector<PortalShortcut> shortcuts;          // for the current bindings
    std::map<std::string, PortalShortcut> by_id;    // shortcut id -> chord
    std::set<std::string> active_ids;               // activated, not yet deactivated
    std::string session_path;                       // "" = no session
    std::string applied_session_path;               // the session Bound for

    std::mutex queue_mutex;
    std::deque<EngineEvent> events;

    struct Response {
        std::uint32_t code = 0;
        std::string session_handle;        // CreateSession: an object path typed s
        std::vector<std::string> bound_ids;  // BindShortcuts: the ids the portal bound
        std::vector<std::string> triggers;  // ... and their trigger descriptions
    };
    // Responses by request path, filled on the dispatch thread, taken by the worker.
    std::mutex inbox_mutex;
    std::condition_variable inbox_cv;
    std::map<std::string, Response> inbox;

    std::mutex start_mutex;
    std::condition_variable start_cv;
    bool startup_done = false;
    std::string start_error;

    std::atomic<bool> stop{false};
    std::atomic<bool> running{false};
    std::atomic<bool> hook{false};
    std::atomic<bool> lost{false};
    std::atomic<bool> portal_present{true};
    std::atomic<bool> rebind_requested{false};
    std::atomic<std::uint32_t> token_counter{0};
    std::thread worker;
};

LinuxHotkeyPortal::LinuxHotkeyPortal(std::vector<Binding> bindings, HotkeyTracker::Options options)
    : impl_(new Impl) {
    impl_->bindings = std::move(bindings);
    impl_->tracker.SetOptions(options);
    impl_->shortcuts = ShortcutsForBindings(impl_->bindings);
    for (const PortalShortcut& shortcut : impl_->shortcuts) {
        impl_->by_id.emplace(shortcut.id, shortcut);
    }
}

LinuxHotkeyPortal::~LinuxHotkeyPortal() {
    Stop();
}

PortalProbeResult ProbeGlobalShortcutsPortal(SessionBus& bus, int timeout_ms) {
    std::string xml;
    const DbusCallResult result =
        bus.CallMethod(kPortalBusName, kPortalObjectPath, kPortalIntrospectInterface, "Introspect",
                       timeout_ms, nullptr,
                       [&xml](DbusArgReader& body) { body.ReadString(xml, kMaxPortalIntrospectionBytes); },
                       /*log_reply_error=*/false);
    return ClassifyPortalProbe(result.ok, result.error_name, xml);
}

bool LinuxHotkeyPortal::Subscribe() {
    SessionBus& bus = *impl_->bus;
    // The Response signal carries no identifier in its body: the request
    // path it is emitted on is what matches it to the call.
    return bus.AddMatchWithInfo(
               kPortalRequestInterface, "Response",
               [this](const DbusSignalInfo& info, DbusArgReader& args) { OnResponse(info.path, args); },
               /*arg0=*/std::string(), kPortalBusName) &&
           bus.AddMatch(kPortalGlobalShortcutsInterface, "Activated",
                        [this](DbusArgReader& args) { OnActivation(true, args); },
                        /*arg0=*/std::string(), kPortalBusName) &&
           bus.AddMatch(kPortalGlobalShortcutsInterface, "Deactivated",
                        [this](DbusArgReader& args) { OnActivation(false, args); },
                        /*arg0=*/std::string(), kPortalBusName) &&
           bus.AddMatch(DBUS_INTERFACE_DBUS, "NameOwnerChanged",
                        [this](DbusArgReader& args) { OnPortalOwnerChanged(args); },
                        kPortalBusName, DBUS_SERVICE_DBUS);
}

void LinuxHotkeyPortal::Start() {
    if (impl_->running.load()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        impl_->tracker.SetBindings(impl_->bindings);
    }
    impl_->stop.store(false);
    impl_->lost.store(false);
    impl_->hook.store(false);
    impl_->portal_present.store(true);
    {
        std::lock_guard<std::mutex> lock(impl_->start_mutex);
        impl_->startup_done = false;
        impl_->start_error.clear();
    }
    impl_->running.store(true);
    try {
        impl_->worker = std::thread([this] { RunLoop(); });
    } catch (...) {
        impl_->running.store(false);
        throw;
    }
    std::unique_lock<std::mutex> lock(impl_->start_mutex);
    impl_->start_cv.wait(lock, [this] { return impl_->startup_done; });
    if (!impl_->start_error.empty()) {
        lock.unlock();
        Stop();
        throw std::runtime_error(impl_->start_error);
    }
}

void LinuxHotkeyPortal::Stop() {
    impl_->stop.store(true);
    impl_->inbox_cv.notify_all();
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
    impl_->running.store(false);
    impl_->hook.store(false);
    {
        std::lock_guard<std::mutex> lock(impl_->inbox_mutex);
        impl_->inbox.clear();
    }
    // ReleaseActive touches the tracker only; the bus is already gone.
    ReleaseActive();
}

bool LinuxHotkeyPortal::PollEvent(EngineEvent& out) {
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    if (impl_->events.empty()) {
        return false;
    }
    out = impl_->events.front();
    impl_->events.pop_front();
    return true;
}

void LinuxHotkeyPortal::SetCancelArmed(bool armed) {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->tracker.SetCancelArmed(armed);
}

void LinuxHotkeyPortal::SetTrackerOptions(const HotkeyTracker::Options& options) {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->tracker.SetOptions(options);
}

void LinuxHotkeyPortal::UpdateBindings(std::vector<Binding> bindings) {
    std::vector<PortalShortcut> fresh;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        // A chord the old bindings held is released against the OLD tracker
        // state before SetBindings clears it, or its release would be lost.
        std::vector<EngineEvent> released;
        for (const std::string& id : impl_->active_ids) {
            const auto found = impl_->by_id.find(id);
            if (found == impl_->by_id.end()) {
                continue;
            }
            for (const std::uint32_t vk : found->second.keys) {
                RawKeyEvent raw;
                raw.vk = vk;
                raw.is_down = false;
                raw.timestamp_ms = NowMs();
                const TrackerResult result = impl_->tracker.Feed(raw);
                released.insert(released.end(), result.events.begin(), result.events.end());
            }
        }
        impl_->active_ids.clear();
        impl_->bindings = std::move(bindings);
        impl_->tracker.SetBindings(impl_->bindings);
        fresh = ShortcutsForBindings(impl_->bindings);
        changed = !SameShortcutSet(fresh, impl_->shortcuts);
        impl_->shortcuts = fresh;
        impl_->by_id.clear();
        for (const PortalShortcut& shortcut : fresh) {
            impl_->by_id.emplace(shortcut.id, shortcut);
        }
        std::lock_guard<std::mutex> queue_lock(impl_->queue_mutex);
        for (const EngineEvent& event : released) {
            impl_->events.push_back(event);
        }
        while (impl_->events.size() > 64) {
            impl_->events.pop_front();
        }
    }
    if (changed) {
        impl_->rebind_requested.store(true);
        impl_->inbox_cv.notify_all();
    }
}

bool LinuxHotkeyPortal::HookInstalled() const {
    return impl_->hook.load();
}

bool LinuxHotkeyPortal::BackendLost() const {
    return impl_->lost.load();
}

std::string LinuxHotkeyPortal::SessionPath() const {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    return impl_->session_path;
}

bool LinuxHotkeyPortal::WaitUntilSettled(int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (impl_->hook.load() || impl_->lost.load()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return impl_->hook.load() || impl_->lost.load();
}

bool PortalBackendLost(const IHotkeyListener* listener) {
    const auto* portal = dynamic_cast<const LinuxHotkeyPortal*>(listener);
    return portal != nullptr && portal->BackendLost();
}

// ---- Worker ---------------------------------------------------------------

std::string LinuxHotkeyPortal::RequestCreateSession(const std::string& token) {
    std::string handle;
    const DbusCallResult result = impl_->bus->CallMethod(
        kPortalBusName, kPortalObjectPath, kPortalGlobalShortcutsInterface, "CreateSession",
        kPortalCallTimeoutMs,
        [&token](DbusArgWriter& args) {
            args.WriteArray("{sv}", [&token](DbusArgWriter& options) {
                options.WriteDictEntry([&token](DbusArgWriter& entry) {
                    entry.WriteString("handle_token");
                    entry.WriteVariant("s", [&token](DbusArgWriter& value) { value.WriteString(token); });
                });
                options.WriteDictEntry([&token](DbusArgWriter& entry) {
                    entry.WriteString("session_handle_token");
                    entry.WriteVariant("s", [&token](DbusArgWriter& value) {
                        value.WriteString("session_" + token);
                    });
                });
            });
        },
        [&handle](DbusArgReader& body) { body.ReadObjectPath(handle); },
        /*log_reply_error=*/false);
    if (!result.ok || !IsValidObjectPath(handle)) {
        lwf::Log::Warning("portal hotkey: CreateSession failed: " +
                          (result.ok ? std::string("the returned request handle is not an object path")
                                     : result.error_name + ": " + lwf::dbus::SanitizeBusText(result.error_message)));
        return "";
    }
    return handle;
}

std::string LinuxHotkeyPortal::RequestBindShortcuts(const std::string& token) {
    std::string handle;
    std::string session;
    std::vector<PortalShortcut> shortcuts;
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        session = impl_->session_path;
        shortcuts = impl_->shortcuts;
    }
    if (session.empty()) {
        return "";
    }
    const DbusCallResult result = impl_->bus->CallMethod(
        kPortalBusName, kPortalObjectPath, kPortalGlobalShortcutsInterface, "BindShortcuts",
        kPortalCallTimeoutMs,
        [&session, &shortcuts, &token](DbusArgWriter& args) {
            args.WriteObjectPath(session);
            // a(sa{sv}): (id, {description, preferred_trigger}) per chord.
            args.WriteArray("(sa{sv})", [&shortcuts](DbusArgWriter& list) {
                for (const PortalShortcut& shortcut : shortcuts) {
                    list.WriteStruct([&shortcut](DbusArgWriter& item) {
                        item.WriteString(shortcut.id);
                        item.WriteArray("{sv}", [&shortcut](DbusArgWriter& vardict) {
                            vardict.WriteDictEntry([&shortcut](DbusArgWriter& entry) {
                                entry.WriteString("description");
                                entry.WriteVariant("s", [&shortcut](DbusArgWriter& value) {
                                    value.WriteString(shortcut.description);
                                });
                            });
                            if (!shortcut.preferred_trigger.empty()) {
                                vardict.WriteDictEntry([&shortcut](DbusArgWriter& entry) {
                                    entry.WriteString("preferred_trigger");
                                    entry.WriteVariant("s", [&shortcut](DbusArgWriter& value) {
                                        value.WriteString(shortcut.preferred_trigger);
                                    });
                                });
                            }
                        });
                    });
                }
            });
            // The daemon has no window: the portal documents an empty parent_window for that.
            args.WriteString("");
            args.WriteArray("{sv}", [&token](DbusArgWriter& options) {
                options.WriteDictEntry([&token](DbusArgWriter& entry) {
                    entry.WriteString("handle_token");
                    entry.WriteVariant("s", [&token](DbusArgWriter& value) { value.WriteString(token); });
                });
            });
        },
        [&handle](DbusArgReader& body) { body.ReadObjectPath(handle); },
        /*log_reply_error=*/false);
    if (!result.ok || !IsValidObjectPath(handle)) {
        lwf::Log::Warning("portal hotkey: BindShortcuts failed: " +
                          (result.ok ? std::string("the returned request handle is not an object path")
                                     : result.error_name + ": " + lwf::dbus::SanitizeBusText(result.error_message)));
        return "";
    }
    return handle;
}

void LinuxHotkeyPortal::CloseRequest(const std::string& path) {
    // A closed request emits no Response; the error is logged by us, once.
    impl_->bus->CallMethod(kPortalBusName, path, kPortalRequestInterface, "Close", kPortalCallTimeoutMs,
                           nullptr, nullptr, /*log_reply_error=*/false);
}

void LinuxHotkeyPortal::CloseSession() {
    std::string session;
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        session = impl_->session_path;
        impl_->session_path.clear();
        impl_->applied_session_path.clear();
    }
    impl_->hook.store(false);
    ReleaseActive();
    if (!session.empty() && impl_->bus != nullptr) {
        impl_->bus->CallMethod(kPortalBusName, session, kPortalSessionInterface, "Close",
                               kPortalCallTimeoutMs, nullptr, nullptr, /*log_reply_error=*/false);
    }
}

void LinuxHotkeyPortal::ReleaseActive() {
    std::vector<EngineEvent> released;
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        for (const std::string& id : impl_->active_ids) {
            const auto found = impl_->by_id.find(id);
            if (found == impl_->by_id.end()) {
                continue;
            }
            for (const std::uint32_t vk : found->second.keys) {
                RawKeyEvent raw;
                raw.vk = vk;
                raw.is_down = false;
                raw.timestamp_ms = NowMs();
                const TrackerResult result = impl_->tracker.Feed(raw);
                released.insert(released.end(), result.events.begin(), result.events.end());
            }
        }
        impl_->active_ids.clear();
    }
    PushEvents(released);
}

void LinuxHotkeyPortal::Fail(const std::string& reason) {
    ReleaseActive();
    impl_->hook.store(false);
    impl_->lost.store(true);
    lwf::Log::Error("portal hotkey: " + reason +
                    "; the GlobalShortcuts backend gives up and the daemon falls back to another "
                    "hotkey backend");
}

void LinuxHotkeyPortal::PushEvents(const std::vector<EngineEvent>& events) {
    if (events.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    for (const EngineEvent& event : events) {
        impl_->events.push_back(event);
        if (impl_->events.size() > 64) {
            impl_->events.pop_front();
        }
    }
}

void LinuxHotkeyPortal::RunLoop() {
    impl_->bus = std::make_unique<SessionBus>();
    const auto fail_start = [this](const std::string& reason) {
        {
            std::lock_guard<std::mutex> lock(impl_->start_mutex);
            impl_->start_error = reason;
            impl_->startup_done = true;
        }
        impl_->start_cv.notify_all();
    };
    if (!impl_->bus->Connect() || !Subscribe()) {
        fail_start("cannot reach the GlobalShortcuts portal: the session bus is unavailable");
        if (impl_->bus != nullptr) {
            impl_->bus->Shutdown();
            impl_->bus.reset();
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->start_mutex);
        impl_->startup_done = true;
    }
    impl_->start_cv.notify_all();

    Stage stage = Stage::NeedSession;
    std::string pending;
    std::int64_t deadline_ms = 0;
    while (!impl_->stop.load()) {
        if (!impl_->bus->IsConnected()) {
            Fail("the session bus connection was lost");
            break;
        }
        if (!impl_->portal_present.load()) {
            Fail("the GlobalShortcuts portal left the session bus");
            break;
        }
        if (impl_->rebind_requested.exchange(false)) {
            // One BindShortcuts per session: a changed set needs a new session.
            CloseSession();
            stage = Stage::NeedSession;
            pending.clear();
        }
        if (stage == Stage::NeedSession) {
            const std::string token =
                "lwf_" + std::to_string(::getpid()) + "_" +
                std::to_string(impl_->token_counter.fetch_add(1) + 1);
            pending = RequestCreateSession(token);
            if (pending.empty()) {
                Fail("CreateSession did not answer");
                break;
            }
            stage = Stage::WaitCreate;
            deadline_ms = NowMs() + kCreateSessionTimeoutMs;
        } else if (stage == Stage::NeedBind) {
            const std::string token =
                "lwf_" + std::to_string(::getpid()) + "_" +
                std::to_string(impl_->token_counter.fetch_add(1) + 1);
            pending = RequestBindShortcuts(token);
            if (pending.empty()) {
                CloseSession();
                Fail("BindShortcuts did not answer");
                break;
            }
            stage = Stage::WaitBind;
            deadline_ms = NowMs() + kBindTimeoutMs;
        } else if (stage == Stage::WaitCreate || stage == Stage::WaitBind) {
            Impl::Response response;
            bool answered = false;
            {
                std::unique_lock<std::mutex> lock(impl_->inbox_mutex);
                const auto found = impl_->inbox.find(pending);
                if (found != impl_->inbox.end()) {
                    response = found->second;
                    impl_->inbox.erase(found);
                    answered = true;
                }
            }
            if (answered) {
                if (stage == Stage::WaitCreate) {
                    std::string session;
                    if (response.code == 0 && IsValidObjectPath(response.session_handle)) {
                        session = response.session_handle;
                    }
                    if (session.empty()) {
                        Fail("the portal refused to create a shortcuts session (response " +
                             std::to_string(response.code) + ")");
                        break;
                    }
                    {
                        std::lock_guard<std::mutex> lock(impl_->state_mutex);
                        impl_->session_path = session;
                    }
                    lwf::Log::Info("portal hotkey: session created at " + session);
                    stage = Stage::NeedBind;
                } else {
                    if (response.code != 0) {
                        CloseRequest(pending);
                        CloseSession();
                        Fail(response.code == 1
                                 ? "the user cancelled the shortcuts dialog"
                                 : "the portal ended the shortcuts request (response " +
                                       std::to_string(response.code) + ")");
                        break;
                    }
                    if (response.bound_ids.empty()) {
                        CloseSession();
                        Fail("the portal bound no shortcuts");
                        break;
                    }
                    {
                        std::lock_guard<std::mutex> lock(impl_->state_mutex);
                        impl_->applied_session_path = impl_->session_path;
                    }
                    impl_->hook.store(true);
                    stage = Stage::Bound;
                    std::string bound;
                    for (std::size_t i = 0; i < response.bound_ids.size(); ++i) {
                        if (i != 0) {
                            bound += ", ";
                        }
                        bound += response.bound_ids[i];
                        if (i < response.triggers.size() && !response.triggers[i].empty()) {
                            bound += " (" + response.triggers[i] + ")";
                        }
                    }
                    lwf::Log::Info("portal hotkey: shortcuts bound through the GlobalShortcuts portal: " +
                                   bound);
                }
            } else if (NowMs() >= deadline_ms) {
                CloseRequest(pending);
                CloseSession();
                Fail(stage == Stage::WaitCreate
                         ? "CreateSession did not answer in time"
                         : "the shortcuts dialog was not answered in time");
                break;
            }
        }
        // The tracker's timers (double-tap window, stuck-key guard) run here,
        // on the worker, exactly as the X11 and evdev loops run them.
        {
            std::vector<EngineEvent> ticked;
            std::lock_guard<std::mutex> lock(impl_->state_mutex);
            ticked = impl_->tracker.Tick(NowMs()).events;
            PushEvents(ticked);
        }
        std::unique_lock<std::mutex> lock(impl_->inbox_mutex);
        impl_->inbox_cv.wait_for(lock, std::chrono::milliseconds(kTickMs), [&] {
            return impl_->stop.load() || impl_->rebind_requested.load() ||
                   impl_->inbox.count(pending) != 0;
        });
    }
    CloseSession();
    impl_->bus->Shutdown();
    impl_->bus.reset();
}

// ---- Dispatch thread ------------------------------------------------------

void LinuxHotkeyPortal::OnResponse(const std::string& path, DbusArgReader& args) {
    Impl::Response response;
    if (!args.ReadUInt32(response.code)) {
        return;
    }
    args.ReadArray([&](DbusArgReader& results) {
        while (!results.AtEnd()) {
            results.ReadDictEntry([&](DbusArgReader& entry) {
                std::string key;
                entry.ReadString(key, kMaxPortalTextBytes);
                entry.ReadVariant([&](DbusArgReader& value) {
                    if (key == "session_handle") {
                        value.ReadString(response.session_handle, kMaxPortalTextBytes);
                    } else if (key == "shortcuts") {
                        value.ReadArray([&](DbusArgReader& list) {
                            while (!list.AtEnd() && response.bound_ids.size() < kMaxResponseShortcuts) {
                                list.ReadStruct([&](DbusArgReader& item) {
                                    std::string id;
                                    item.ReadString(id, kMaxPortalTextBytes);
                                    response.bound_ids.push_back(id);
                                    std::string trigger;
                                    item.ReadArray([&](DbusArgReader& vardict) {
                                        while (!vardict.AtEnd()) {
                                            vardict.ReadDictEntry([&](DbusArgReader& field) {
                                                std::string name;
                                                field.ReadString(name, kMaxPortalTextBytes);
                                                field.ReadVariant([&](DbusArgReader& text) {
                                                    if (name == "trigger_description") {
                                                        text.ReadString(trigger, kMaxPortalTextBytes);
                                                    } else {
                                                        text.Skip();
                                                    }
                                                });
                                            });
                                        }
                                    });
                                    response.triggers.push_back(trigger);
                                });
                            }
                        });
                    }
                });
            });
        }
    });
    {
        std::lock_guard<std::mutex> lock(impl_->inbox_mutex);
        while (impl_->inbox.size() >= kMaxInboxEntries) {
            impl_->inbox.erase(impl_->inbox.begin());
        }
        impl_->inbox[path] = std::move(response);
    }
    impl_->inbox_cv.notify_all();
}

void LinuxHotkeyPortal::OnActivation(bool active, DbusArgReader& args) {
    std::string session;
    std::string id;
    if (!args.ReadObjectPath(session) || !args.ReadString(id, kMaxPortalTextBytes)) {
        return;
    }
    std::vector<EngineEvent> events;
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        if (!impl_->hook.load() || session != impl_->applied_session_path) {
            return;
        }
        const auto found = impl_->by_id.find(id);
        if (found == impl_->by_id.end()) {
            return;
        }
        if (active) {
            if (!impl_->active_ids.insert(id).second) {
                return;  // already held: the portal repeated itself
            }
        } else if (impl_->active_ids.erase(id) == 0) {
            return;  // a release without a press
        }
        // The whole chord goes down (the last key completes it and emits the
        // event) or up (the first key releases it); the tracker treats a
        // repeated key either way as a no-op, exactly like the X11 synthesis.
        for (const std::uint32_t vk : found->second.keys) {
            RawKeyEvent raw;
            raw.vk = vk;
            raw.is_down = active;
            raw.timestamp_ms = NowMs();
            const TrackerResult result = impl_->tracker.Feed(raw);
            events.insert(events.end(), result.events.begin(), result.events.end());
        }
    }
    PushEvents(events);
}

void LinuxHotkeyPortal::OnPortalOwnerChanged(DbusArgReader& args) {
    std::string name;
    std::string old_owner;
    std::string new_owner;
    if (!args.ReadString(name, kMaxPortalTextBytes) || !args.ReadString(old_owner, kMaxPortalTextBytes) ||
        !args.ReadString(new_owner, kMaxPortalTextBytes)) {
        return;
    }
    if (name != kPortalBusName || !new_owner.empty()) {
        return;
    }
    // The portal's sessions die with its connection; release what it had
    // activated and let the worker give up.
    ReleaseActive();
    impl_->hook.store(false);
    impl_->portal_present.store(false);
    impl_->inbox_cv.notify_all();
}

}  // namespace lwf::linuxplatform
