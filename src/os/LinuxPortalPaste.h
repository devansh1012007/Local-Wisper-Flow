#pragma once

// Issue #82: the `portal` Wayland paste backend (built only with libdbus-1,
// LWF_HAVE_DBUS). Once the dictation is on the clipboard the Ctrl+V chord
// is sent through the XDG Desktop Portal RemoteDesktop API on the session
// bus, so the text lands in the focused application without a keypress.
//
// Names, argument types and values below are the ones the portal project
// documents in its interface XML (data/org.freedesktop.portal.RemoteDesktop.xml,
// data/org.freedesktop.portal.Request.xml, data/org.freedesktop.portal.Session.xml
// in the xdg-desktop-portal repository, read 2026-12-29):
//
//   CreateSession(a{sv} options) -> o handle
//   SelectDevices(o session_handle, a{sv} options) -> o handle
//       options "types" (u): bitmask, 1 = KEYBOARD
//   Start(o session_handle, s parent_window, a{sv} options) -> o handle
//       response results "devices" (u): the bitmask the user granted
//   NotifyKeyboardKeysym(o session_handle, a{sv} options, i keysym, u state)
//       state 1 = pressed, 0 = released
//   org.freedesktop.portal.Request.Response(u response, a{sv} results)
//       emitted on the request handle; response 0 = success, 1 = the user
//       cancelled, 2 = ended in some other way
//   org.freedesktop.portal.Session.Closed(a{sv} details)
//       emitted on the session handle
//
// The `handle` every request returns is the object path its Response
// signal is emitted on. Because the signal may arrive before the call
// returns, the driver subscribes to Response BEFORE the first call and
// matches each signal to a request by that path (the Request documentation
// describes exactly this ordering). The CreateSession results carry
// `session_handle` as a string, not an object path - the specification
// notes the type was implemented that way and stays so for compatibility -
// while every method taking a session handle wants an object path; the
// driver converts and validates between the two.
//
// Every failure is reported by PasteChord() returning false with a reason,
// and the caller then falls back to the manual paste. Nothing here throws.

#include "os/LinuxDbus.h"
#include "os/LinuxWaylandPaste.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <condition_variable>
#include <map>

namespace lwf::waylandpaste {

// ---- The portal on the session bus ---------------------------------------
constexpr char kPortalBusName[] = "org.freedesktop.portal.Desktop";
constexpr char kPortalObjectPath[] = "/org/freedesktop/portal/desktop";
constexpr char kRemoteDesktopInterface[] = "org.freedesktop.portal.RemoteDesktop";
constexpr char kRequestInterface[] = "org.freedesktop.portal.Request";
constexpr char kSessionInterface[] = "org.freedesktop.portal.Session";
constexpr char kResponseMember[] = "Response";
constexpr char kClosedMember[] = "Closed";

// AvailableDeviceTypes / the SelectDevices "types" bitmask: 1 KEYBOARD.
constexpr std::uint32_t kDeviceKeyboard = 1;
// The Response codes.
constexpr std::uint32_t kResponseSuccess = 0;
constexpr std::uint32_t kResponseCancelled = 1;
constexpr std::uint32_t kResponseOther = 2;

// Why a paste through the portal did not happen. Fixed vocabulary: the log
// line, the doctor and the tests name these.
enum class PortalFailure {
    None,            // the chord was sent
    NoTransport,     // no session bus, or the connection failed
    PortalAbsent,    // the portal object does not offer RemoteDesktop
    CallFailed,      // a method call errored, timed out or answered oddly
    Timeout,         // a request got no Response in time
    Denied,          // Response 1: the user cancelled the portal dialog
    EndedOther,      // Response 2: the interaction ended some other way
    NoKeyboard,      // Start granted no keyboard access
    NoSessionHandle, // CreateSession answered without a usable session handle
    SessionClosed,   // the portal closed the session while the chord was sent
};
const char* ToString(PortalFailure failure);

// What the driver needs from a session-bus connection. The production
// transport wraps lwf::dbus::SessionBus (MakeSessionBusTransport); tests
// install a fake. Calls are blocking and bounded by their timeout.
class PortalTransport {
public:
    virtual ~PortalTransport() = default;

    // Opens the connection; false when there is no session bus or it does
    // not answer.
    virtual bool Connect() = 0;
    // True when the portal object's introspection names the RemoteDesktop
    // interface.
    virtual bool HasRemoteDesktop() = 0;
    // Delivers the portal's broadcast `member` of `interface` to `handler`.
    // Only signals the portal itself sent may reach the handler: the
    // production transport pins the sender to the portal's bus name
    // through the wrapper's sender check.
    virtual bool Subscribe(const std::string& interface, const std::string& member,
                           const dbus::DbusSignalHandler& handler) = 0;
    // A method call addressed to the portal on `path` (the portal object, a
    // request handle or a session handle).
    virtual dbus::DbusCallResult Call(const std::string& path, const std::string& interface,
                                      const std::string& member, int timeout_ms,
                                      const dbus::DbusArgAppender& append,
                                      const dbus::DbusReplyReader& read_reply) = 0;
    // Ends the connection and every subscription.
    virtual void Close() = 0;
};

std::unique_ptr<PortalTransport> MakeSessionBusTransport();

// True when a session bus is reachable and its portal offers the
// RemoteDesktop interface (the doctor's probe). Never throws.
bool RemoteDesktopPortalAvailable();

// Drives the paste chord through the portal. One instance belongs to one
// thread (the daemon's injection thread): every member except the
// destructor runs there, while the signal handlers run on the transport's
// dispatch thread and touch only mutex-guarded state. The started session
// is kept between calls - the user answers the portal's dialog once per
// daemon run, not once per dictation - until the portal closes it or a
// call fails; the next paste then creates a new session.
class PortalPaste {
public:
    struct Timeouts {
        int call_ms = 2000;      // one method call
        int request_ms = 10000;  // CreateSession / SelectDevices: no dialog expected
        int dialog_ms = 60000;   // Start: the user answers a dialog
    };

    // Production timeouts; tests pass their own short ones.
    explicit PortalPaste(std::unique_ptr<PortalTransport> transport);
    PortalPaste(std::unique_ptr<PortalTransport> transport, Timeouts timeouts);
    ~PortalPaste();

    PortalPaste(const PortalPaste&) = delete;
    PortalPaste& operator=(const PortalPaste&) = delete;

    // Sends Ctrl down, V down, V up, Ctrl up to the focused application.
    // True when the portal accepted every key event; false with
    // LastFailure() naming why, in which case the dictation is still on the
    // clipboard and the caller falls back to the manual paste.
    bool PasteChord();
    PortalFailure LastFailure() const { return failure_; }

    // True while a started session is kept for the next paste.
    bool SessionReady() const { return session_ready_; }
    // True once the portal announced Closed for the kept session - a
    // broadcast, so it is seen some time after the portal sent it. The next
    // PasteChord() creates a new session; a chord during which the session
    // closes is not reported as a paste (the next one may have to be sent
    // by hand, which is safer than sending it twice).
    bool SessionClosed();

    // Drops the kept session and the connection; the next PasteChord()
    // starts over. Also what PasteChord() does after any failure.
    void Reset();

private:
    // One Response signal, reduced to what the driver reads from it.
    struct PortalResponse {
        std::uint32_t code = kResponseOther;
        // CreateSession's result: the session handle as the portal sent it
        // (a string holding an object path).
        std::string session_handle;
        bool has_session_handle = false;
        // Start's result: the devices the user granted.
        std::uint32_t devices = 0;
        bool has_devices = false;
        // A results value of an unexpected type: the request is treated as
        // failed rather than guessed at.
        bool malformed = false;
    };

    bool ConnectAndSubscribe();
    bool EnsureSession();
    // Calls `member` on the portal object; `token` is the request's
    // handle_token, registered before the call so the Response handler
    // accepts the request's path. Returns the request handle.
    bool CallRequest(const char* member, const std::string& token,
                     const dbus::DbusArgAppender& append, std::string& request);
    // Waits for the Response of the request at `request`; sets failure_
    // (Timeout, CallFailed) when it does not arrive or is not readable.
    bool WaitResponse(const std::string& request, int timeout_ms, PortalResponse& response);
    bool NotifyKeysym(const ChordKey& key);
    void DropSession();
    std::string NextToken(const char* prefix);
    void OnResponse(dbus::DbusArgReader& args);
    void OnClosed(dbus::DbusArgReader& args);
    // Reads the `a{sv} results` of a Response into the record.
    static void ReadResults(dbus::DbusArgReader& dict, PortalResponse& response);

    std::unique_ptr<PortalTransport> transport_;
    const Timeouts timeouts_;

    // Owning thread only.
    bool connected_ = false;
    bool session_ready_ = false;
    std::string session_handle_;
    PortalFailure failure_ = PortalFailure::None;
    std::uint64_t token_counter_ = 0;

    // Shared with the dispatch thread.
    std::mutex mutex_;
    std::condition_variable changed_;
    // Responses received for the pending request paths, by path.
    std::map<std::string, PortalResponse> responses_;
    // The last path element of every request in flight: a Response is
    // stored only for such a path, so another client's portal traffic is
    // neither kept nor mistaken for ours.
    std::set<std::string> pending_tokens_;
    // The session whose Closed signal marks session_closed_.
    std::string watched_session_;
    bool session_closed_ = false;
};

}  // namespace lwf::waylandpaste
