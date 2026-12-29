#pragma once

// Issue #83: the Wayland GlobalShortcuts portal hotkey backend (Linux, needs
// libdbus-1 at build time - LWF_HAVE_DBUS; the glue lives in LinuxDbus.h).
//
// Built on the pure decisions of LinuxHotkeyPortalModel.h. The daemon binds
// its chords through the portal in a short handshake - CreateSession, then
// BindShortcuts, each answered by a Response signal on the request's object
// path (the user may be shown a dialog for the second) - and subscribes to
// the session's Activated / Deactivated signals. An activation feeds the SAME
// portable HotkeyTracker the X11 grab feeds: every key of the shortcut's chord
// as a press, then every key as a release, so hold-to-talk, the double-tap
// hands-free toggle, modifier-only chords and the armed cancel chord behave
// exactly as on X11.
//
// Threading contract:
//  - Start/Stop/PollEvent/UpdateBindings/SetCancelArmed/SetTrackerOptions run
//    on the daemon thread and never concurrently. Start() returns once the
//    session bus is connected and the subscriptions are in place (it throws
//    when they are not); the handshake itself runs on the worker, because the
//    BindShortcuts dialog may wait for the user indefinitely.
//  - The worker owns the bus (Connect/Shutdown) and drives the handshake;
//    every call it makes is bounded by the wrapper's timeout.
//  - Signal handlers run on the bus dispatch thread: they feed the tracker
//    under the state lock, queue events and return at once - they never call
//    a blocking bus member.
//  - BackendLost() turns true once the backend gave up (denied dialog,
//    timeout, the portal leaving the bus, the bus lost). The daemon then
//    rebuilds its listener through the factory, which re-probes and falls
//    back to evdev or to no backend.
//  - A shortcuts dialog is shown at most once per binding SET: a reload that
//    keeps the hotkeys rebinds nothing; a changed set closes the session and
//    binds again (the portal allows one BindShortcuts per session).

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/IHotkeyListener.h"
#include "os/LinuxHotkeyPortalModel.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace lwf::dbus {
class SessionBus;
class DbusArgReader;
}  // namespace lwf::dbus

namespace lwf::linuxplatform {

// Bound on the probe's Introspect round trip (ms).
constexpr int kPortalProbeTimeoutMs = 1500;

// The capability probe on a connected bus: one bounded Introspect of the
// portal object, classified by ClassifyPortalProbe. The probe's own errors
// are not logged here - the caller reports the verdict.
PortalProbeResult ProbeGlobalShortcutsPortal(lwf::dbus::SessionBus& bus,
                                             int timeout_ms = kPortalProbeTimeoutMs);

class LinuxHotkeyPortal final : public IHotkeyListener {
public:
    LinuxHotkeyPortal(std::vector<Binding> bindings, HotkeyTracker::Options options);
    ~LinuxHotkeyPortal() override;  // Stop()

    LinuxHotkeyPortal(const LinuxHotkeyPortal&) = delete;
    LinuxHotkeyPortal& operator=(const LinuxHotkeyPortal&) = delete;

    // Connects the bus, installs the subscriptions and starts the handshake
    // on the worker. Throws when there is no session bus or the subscriptions
    // cannot be installed; nothing is left behind in that case.
    void Start() override;
    // Ends the worker (which closes the portal session) and the bus. Idempotent.
    void Stop() override;
    bool PollEvent(EngineEvent& out) override;
    void SetCancelArmed(bool armed) override;
    // Swaps the chords; a changed shortcut set is rebound on the worker.
    void UpdateBindings(std::vector<Binding> bindings) override;
    void SetTrackerOptions(const HotkeyTracker::Options& options);

    // True from a successful BindShortcuts until the backend is lost or stopped.
    bool HookInstalled() const;
    // True once the backend gave up (see the class comment).
    bool BackendLost() const;
    // The session path the portal assigned ("" before CreateSession answered).
    std::string SessionPath() const;

    // Test seam: true once bound or lost, false when `timeout_ms` passed first.
    bool WaitUntilSettled(int timeout_ms);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    void RunLoop();
    bool Subscribe();
    // One bounded call each; "" when it failed (the cause is logged).
    std::string RequestCreateSession(const std::string& token);
    std::string RequestBindShortcuts(const std::string& token);
    void CloseRequest(const std::string& path);
    void CloseSession();
    // Releases every chord the portal reported active, so a lost backend can
    // never leave hold-to-talk stuck. Callers hold no other lock.
    void ReleaseActive();
    void Fail(const std::string& reason);
    void PushEvents(const std::vector<EngineEvent>& events);
    // Dispatch-thread side.
    void OnResponse(const std::string& path, lwf::dbus::DbusArgReader& args);
    void OnActivation(bool active, lwf::dbus::DbusArgReader& args);
    void OnPortalOwnerChanged(lwf::dbus::DbusArgReader& args);
};

// True when `listener` is a portal listener whose backend gave up. The
// daemon loop asks this every pass and rebuilds the listener when it is true.
bool PortalBackendLost(const IHotkeyListener* listener);

}  // namespace lwf::linuxplatform
