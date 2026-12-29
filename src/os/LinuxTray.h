#pragma once

// Linux lane (issue #84, part 3 of 3): the StatusNotifierItem tray indicator.
//
// Built on the generic session-bus wrapper (LinuxDbus.h) and the pure model
// (LinuxTrayModel.h). Two objects are exported on the session bus:
//  - /StatusNotifierItem implements org.kde.StatusNotifierItem
//    (https://www.freedesktop.org/wiki/Specifications/StatusNotifierItem/):
//    properties Category, Id, Title, Status, WindowId, IconName, IconPixmap,
//    AttentionIconName, AttentionIconPixmap, AttentionMovieName,
//    OverlayIconName, OverlayIconPixmap, ToolTip, ItemIsMenu and Menu, read
//    through org.freedesktop.DBus.Properties (read-only); methods Activate,
//    SecondaryActivate, Scroll and ContextMenuEvent; signals PropertiesChanged
//    plus the specification's NewStatus / NewToolTip.
//  - /MenuBar implements a minimal com.canonical.dbusmenu: GetLayout,
//    GetGroupProperties, GetProperty, Event, AboutToShow, AboutToShowGroup;
//    signals ItemsPropertiesUpdated and LayoutUpdated.
// The daemon owns the unique name org.kde.StatusNotifierItem-<pid>-1.
//
// Threading contract:
//  - OnTrayState runs on whichever thread changed the daemon state, under the
//    tracker's lock. It only queues the snapshot and wakes the tray's own
//    worker thread, which builds the view and emits the signals.
//  - Method handlers run on the bus dispatch thread. The menu actions are
//    handed to the TrayActions callbacks there, so those must return at once
//    (raise a flag the daemon loop drains) - a slow callback stalls every
//    other D-Bus call of the daemon.
//  - Start/Stop/HandleWatcherChange belong to the daemon main thread and
//    never run concurrently. Stop detaches the sink, joins the worker,
//    unexports both objects and then shuts the bus down (name released,
//    connection closed).
//  - The watcher subscription (SetWatcherListener) is served on the bus
//    dispatch thread: the listener must only raise a flag for the main
//    thread, which answers with Start() or HandleWatcherChange().

#include "os/LinuxTrayStateSource.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace lwf::dbus {
class SessionBus;
}

namespace lwf::tray {

// What the tray's menu and activation methods ask the daemon to do. Both run
// on the D-Bus dispatch thread (see above); both must be set.
struct TrayActions {
    std::function<void()> toggle_pause;
    std::function<void()> open_settings;
};

// SECURITY: what the exported DBusMenu methods accept before doing any work.
// Both lists of a call are chosen by the caller, so reading them unbounded
// let one message keep the dispatch thread busy for as long as the caller
// liked (measured before these caps: a 17 MB GetGroupProperties ran for
// minutes and SIGTERM was not honoured). A host asks for a handful of rows
// and names at a time - this menu has four nodes and at most six properties
// on one - so a longer list is refused with InvalidArgs before an entry is
// stored for it; the handler's work never grows with the caller's numbers.
constexpr std::size_t kMaxGroupIds = 64;       // ids per GetGroupProperties / AboutToShowGroup
constexpr std::size_t kMaxPropertyNames = 16;  // names per GetLayout / GetGroupProperties

// The longest string the tray compares a caller's argument against is an
// interface name (31 bytes). D-Bus caps every name at 255 bytes, so a longer
// argument is refused before a copy is made for it.
constexpr std::size_t kMaxNameBytes = 255;

// The bounded retry an owner runs while it keeps the tray enabled but the
// item is not registered - a watcher that is up but did not answer in time
// (the shell's main thread is busy at login) sends no further signal, so
// without a retry the tray would stay off until SIGHUP or a restart. Pure:
// the owner asks RetryDue(now) on every pass of its loop. The first answer
// after a failure (or after Reset) arms the first delay; each retry fires
// once its delay has passed; after the last one the answer stays false until
// Reset(), which the owner calls once the item is registered or the tray is
// stopped. Every attempt stays the bounded Start().
class TrayRetrySchedule {
public:
    static constexpr int kDelaysMs[] = {5000, 15000, 60000};
    static constexpr int kRetryCount = 3;
    // The delays as one log-friendly phrase: "5 s, 15 s and 60 s".
    static std::string Describe();
    bool RetryDue(std::chrono::steady_clock::time_point now);
    void Reset();
    int retries_left() const { return kRetryCount - fired_; }

private:
    int fired_ = 0;      // retries that fired since the last Reset
    bool armed_ = false; // a failure was seen and the next retry has a due time
    std::chrono::steady_clock::time_point due_{};
};

class LinuxTray final : public TrayStateSink {
public:
    LinuxTray();
    ~LinuxTray() override;  // Stop()

    LinuxTray(const LinuxTray&) = delete;
    LinuxTray& operator=(const LinuxTray&) = delete;

    // The unique bus name of this process's item: org.kde.StatusNotifierItem-<pid>-1.
    static std::string ItemBusName();

    // Full startup: connect, check for a tray host, own the name, export both
    // objects, register with the watcher - and keep watching the bus for the
    // watcher. False, with the cause logged once, when there is no session
    // bus, no tray host is registered (the watcher is absent or its
    // IsStatusNotifierHostRegistered property is false), the name is taken or
    // an object cannot be exported. A tray that found no host stays connected
    // and keeps watching: when org.kde.StatusNotifierWatcher appears later
    // (a daemon autostarted at login can race the shell) the watcher listener
    // runs, and the owner's next Start() completes the startup. Every
    // property answers from the tracker's published snapshot, which is
    // seeded before the item is registered. True only once the item is
    // exported AND registered; calling Start() again on an
    // attached item just brings its registration up to date.
    bool Start(TrayStateTracker& tracker, TrayActions&& actions);

    // Everything Start does except the tray-host check and the watcher
    // registration: connect, own the name, export both objects, start the
    // worker and attach to `tracker`. This is how a test talks to the item
    // on a bus that has no StatusNotifierWatcher at all.
    bool Attach(TrayStateTracker& tracker, TrayActions&& actions);

    // Best-effort org.kde.StatusNotifierWatcher.RegisterStatusNotifierItem
    // for /StatusNotifierItem. Called by Start; a false return is logged.
    bool RegisterWithWatcher();

    // The function run on the D-Bus dispatch thread whenever
    // org.kde.StatusNotifierWatcher appears on the session bus, leaves it or
    // reports a registered host. It must return at once and only wake the
    // owner (raise a flag); the owner answers on its own thread with Start()
    // while the tray is not attached, or HandleWatcherChange() once it is.
    // Set it before Start(); it survives Stop().
    void SetWatcherListener(std::function<void()> listener);

    // The owner's reaction to a watcher change, on the thread that calls
    // Start()/Stop(): an attached item registers with a watcher that
    // appeared (and is still marked unregistered until that succeeds), and
    // is marked unregistered when the watcher left. Nothing to do while not
    // attached: the owner calls Start() for that case, which needs its tracker
    // and actions. Idempotent between two watcher changes. An owner change
    // registers again even while the item is registered (the new owner has
    // not heard of it); a StatusNotifierHostRegistered signal from the
    // watcher that already has the item does not.
    void HandleWatcherChange();

    // True while the item is exported (between a successful Attach/Start and
    // Stop). A tray that found no tray host is connected but not attached.
    bool Attached() const { return tracker_ != nullptr; }

    // True while the item is registered with the watcher: from a Start() that
    // succeeded until the watcher leaves the bus, Stop(), or a failed
    // re-registration. An exported item can be unregistered (no watcher).
    bool Registered() const { return registered_; }

    // Stops the worker, detaches from the tracker, unexports both objects,
    // releases the name and closes the bus - in that order. Idempotent.
    void Stop();

    // TrayStateSink: queues `snapshot` for the worker and returns at once.
    void OnTrayState(TraySnapshot snapshot) override;

    // Test/diagnostic seam: waits until the worker has published every queued
    // snapshot. False when `timeout_ms` passed first.
    bool WaitUntilIdleFor(int timeout_ms);

private:
    // Reads IsStatusNotifierHostRegistered from the watcher on the connected
    // bus. False when the watcher is absent, errors, or answers false.
    bool TrayHostRegistered();

    // Subscribes to the watcher's comings and goings on the connected bus.
    bool WatchWatcher();
    // Dispatch-thread side of the subscription: records the change and runs
    // the watcher listener.
    void OnWatcherPresence(bool present);
    void OnHostRegistered();
    // One host probe and registration on the connected bus, as the owner's
    // Start() and HandleWatcherChange() run it: sets registered_ and logs the
    // outcome once per change (a retry that fails the same way logs nothing).
    bool ProbeHostAndRegister();
    void LogOutcome(bool warning, const std::string& line);

    // Name, exports, worker, sink - on an already connected bus.
    bool FinishAttach(TrayStateTracker& tracker, TrayActions&& actions);

    void RunWorker();
    // Emits the D-Bus signals that carry the change from the published view
    // to `view`; the first call publishes every property, and a view that
    // differs in nothing a host can see emits nothing and keeps the revision.
    void Publish(const TrayView& view);

    std::unique_ptr<lwf::dbus::SessionBus> bus_;
    TrayStateTracker* tracker_ = nullptr;  // set by FinishAttach, cleared by Stop
    bool item_exported_ = false;  // FinishAttach exported /StatusNotifierItem
    bool menu_exported_ = false;  // FinishAttach exported /MenuBar
    bool registered_ = false;     // main thread only: RegisterWithWatcher succeeded
    std::function<void()> watcher_listener_;  // set by the owner before Start; run on the dispatch thread
    std::atomic<bool> watcher_present_{false};  // written on the dispatch thread
    // Bumped on the dispatch thread for every watcher change seen:
    // NameOwnerChanged (the watcher appeared or left) and
    // StatusNotifierHostRegistered are counted apart, because an owner change
    // registers again while the item is registered and a host signal does not.
    std::atomic<std::uint32_t> watcher_owner_changes_{0};
    std::atomic<std::uint32_t> watcher_host_signals_{0};
    std::uint32_t watcher_owner_handled_ = 0;  // main thread only: already acted on
    std::uint32_t watcher_host_handled_ = 0;   // main thread only
    std::string last_outcome_;                 // main thread only: the last logged outcome line

    // The published view, read by the bus handlers and written by the worker.
    std::mutex mutex_;
    TrayActions actions_;
    TrayView published_;
    bool has_published_ = false;
    std::uint32_t revision_ = 0;  // DBusMenu layout revision; bumped per publish

    mutable std::mutex queue_mutex_;
    std::condition_variable worker_cv_;  // wakes the worker
    std::condition_variable idle_cv_;    // wakes WaitUntilIdleFor
    std::deque<TraySnapshot> queue_;     // newest last; bounded (see .cpp)
    int busy_ = 0;                       // snapshots the worker is publishing

    std::atomic<bool> stop_{false};
    std::atomic<bool> disconnect_logged_{false};
    std::thread worker_;
};

}  // namespace lwf::tray
