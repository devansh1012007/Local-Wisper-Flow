#pragma once

// Linux lane (issue #84, part 3 of 3): the StatusNotifierItem tray indicator.
//
// Built on the generic session-bus wrapper (LinuxDbus.h) and the pure model
// (LinuxTrayModel.h). Two objects are exported on the session bus:
//  - /StatusNotifierItem implements org.kde.StatusNotifierItem
//    (https://www.freedesktop.org/wiki/Specifications/StatusNotifierItem/):
//    properties Category, Id, Title, Status, IconName, AttentionIconName,
//    OverlayIconName, IconPixmap, AttentionIconPixmap, OverlayIconPixmap,
//    ToolTip, ItemIsMenu and Menu, read through org.freedesktop.DBus.Properties
//    (read-only); methods Activate, SecondaryActivate, Scroll and
//    ContextMenuEvent; signals PropertiesChanged plus the specification's
//    NewStatus / NewToolTip.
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
//  - Start/Stop belong to the daemon main thread and never run concurrently.
//    Stop detaches the sink, joins the worker, unexports both objects and
//    then shuts the bus down (name released, connection closed).

#include "os/LinuxTrayStateSource.h"

#include <atomic>
#include <condition_variable>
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

class LinuxTray final : public TrayStateSink {
public:
    LinuxTray();
    ~LinuxTray() override;  // Stop()

    LinuxTray(const LinuxTray&) = delete;
    LinuxTray& operator=(const LinuxTray&) = delete;

    // The unique bus name of this process's item: org.kde.StatusNotifierItem-<pid>-1.
    static std::string ItemBusName();

    // Full startup. False, with the cause logged once, when there is no
    // session bus, no tray host is registered (the watcher is absent or its
    // IsStatusNotifierHostRegistered property is false), the name is taken or
    // an object cannot be exported. Never retries: a later Start is the
    // caller's decision. True once the item is exported and registered with
    // the watcher (a failed registration is logged and reported as false).
    bool Start(TrayStateTracker& tracker, TrayActions&& actions);

    // Everything Start does except the tray-host check and the watcher
    // registration: connect, own the name, export both objects, start the
    // worker and attach to `tracker`. This is how a test talks to the item
    // on a bus that has no StatusNotifierWatcher at all.
    bool Attach(TrayStateTracker& tracker, TrayActions&& actions);

    // Best-effort org.kde.StatusNotifierWatcher.RegisterStatusNotifierItem
    // for /StatusNotifierItem. Called by Start; a false return is logged.
    bool RegisterWithWatcher();

    // True while the item is exported (between a successful Attach/Start and
    // Stop).
    bool Attached() const { return bus_ != nullptr; }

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

    // Name, exports, worker, sink - on an already connected bus.
    bool FinishAttach(TrayStateTracker& tracker, TrayActions&& actions);

    void RunWorker();
    // Emits the D-Bus signals that carry the change from the published view
    // to `view`; the first call publishes every property.
    void Publish(const TrayView& view);

    std::unique_ptr<lwf::dbus::SessionBus> bus_;
    TrayStateTracker* tracker_ = nullptr;  // set by FinishAttach, cleared by Stop
    bool item_exported_ = false;  // FinishAttach exported /StatusNotifierItem
    bool menu_exported_ = false;  // FinishAttach exported /MenuBar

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
