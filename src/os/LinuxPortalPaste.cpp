#include "os/LinuxPortalPaste.h"

#include "core/Log.h"

#include <unistd.h>

#include <chrono>
#include <iterator>
#include <random>
#include <utility>

namespace lwf::waylandpaste {
namespace {

using lwf::dbus::DbusArgReader;
using lwf::dbus::DbusArgWriter;
using lwf::dbus::DbusCallResult;
using lwf::dbus::DbusSignalHandler;

// The introspection XML of a portal is a few tens of kilobytes; a reply
// beyond this bound is refused rather than copied into memory unbounded.
constexpr std::size_t kMaxIntrospectBytes = 1024 * 1024;
// Bound on a results key the driver compares against its two names.
constexpr std::size_t kMaxResultKeyBytes = 64;
// What the introspection of the RemoteDesktop interface looks like in
// GDBus's XML: the element with that exact name.
constexpr char kRemoteDesktopInterfaceTag[] =
    "<interface name=\"org.freedesktop.portal.RemoteDesktop\">";
constexpr char kIntrospectInterface[] = "org.freedesktop.DBus.Introspectable";
constexpr char kIntrospectMember[] = "Introspect";

void Warn(const std::string& line) {
    lwf::Log::Warning("wayland paste: portal: " + line);
}

std::string Describe(const DbusCallResult& result) {
    return lwf::dbus::SanitizeBusText(result.error_name) + ": " +
           lwf::dbus::SanitizeBusText(result.error_message);
}

std::string Hex(std::uint64_t value) {
    static const char* const digits = "0123456789abcdef";
    std::string text;
    do {
        text.insert(text.begin(), digits[value & 0xf]);
        value >>= 4;
    } while (value != 0);
    return text;
}

// The last element of an object path: the caller's handle_token of a
// portal request path.
std::string LastPathElement(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void AddStringOption(DbusArgWriter& dict, const char* key, const std::string& value) {
    dict.WriteDictEntry([&dict, key, &value](DbusArgWriter& entry) {
        entry.WriteString(key);
        entry.WriteVariant("s", [&value](DbusArgWriter& variant) { variant.WriteString(value); });
    });
}

void AddUint32Option(DbusArgWriter& dict, const char* key, std::uint32_t value) {
    dict.WriteDictEntry([&dict, key, value](DbusArgWriter& entry) {
        entry.WriteString(key);
        entry.WriteVariant("u", [value](DbusArgWriter& variant) { variant.WriteUInt32(value); });
    });
}

// The production transport: the wrapper's private session-bus connection,
// every call addressed to the portal.
class SessionBusPortalTransport final : public PortalTransport {
public:
    bool Connect() override { return bus_.Connect(); }

    bool HasRemoteDesktop() override {
        std::string xml;
        const DbusCallResult result = bus_.CallMethod(
            kPortalBusName, kPortalObjectPath, kIntrospectInterface, kIntrospectMember,
            lwf::dbus::kDefaultCallTimeoutMs, nullptr,
            [&xml](DbusArgReader& reply) { reply.ReadString(xml, kMaxIntrospectBytes); },
            /*log_reply_error=*/false);
        return result.ok && xml.find(kRemoteDesktopInterfaceTag) != std::string::npos;
    }

    bool Subscribe(const std::string& interface, const std::string& member,
                   const DbusSignalHandler& handler) override {
        return bus_.AddMatch(interface, member, handler, std::string(), kPortalBusName);
    }

    DbusCallResult Call(const std::string& path, const std::string& interface,
                        const std::string& member, int timeout_ms,
                        const lwf::dbus::DbusArgAppender& append,
                        const lwf::dbus::DbusReplyReader& read_reply) override {
        return bus_.CallMethod(kPortalBusName, path, interface, member, timeout_ms, append,
                               read_reply);
    }

    void Close() override { bus_.Shutdown(); }

private:
    lwf::dbus::SessionBus bus_;
};

}  // namespace

std::unique_ptr<PortalTransport> MakeSessionBusTransport() {
    return std::make_unique<SessionBusPortalTransport>();
}

bool RemoteDesktopPortalAvailable() {
    std::unique_ptr<PortalTransport> transport = MakeSessionBusTransport();
    if (!transport->Connect()) {
        return false;
    }
    const bool present = transport->HasRemoteDesktop();
    transport->Close();
    return present;
}

const char* ToString(PortalFailure failure) {
    switch (failure) {
        case PortalFailure::None:
            return "none";
        case PortalFailure::NoTransport:
            return "no session bus";
        case PortalFailure::PortalAbsent:
            return "the portal does not offer org.freedesktop.portal.RemoteDesktop";
        case PortalFailure::CallFailed:
            return "a portal call failed";
        case PortalFailure::Timeout:
            return "the portal did not answer in time";
        case PortalFailure::Denied:
            return "the portal request was cancelled";
        case PortalFailure::EndedOther:
            return "the portal request ended without success";
        case PortalFailure::NoKeyboard:
            return "the portal granted no keyboard access";
        case PortalFailure::NoSessionHandle:
            return "the portal returned no usable session handle";
        case PortalFailure::SessionClosed:
            return "the portal closed the session";
    }
    return "unknown";
}

PortalPaste::PortalPaste(std::unique_ptr<PortalTransport> transport)
    : PortalPaste(std::move(transport), Timeouts()) {}

PortalPaste::PortalPaste(std::unique_ptr<PortalTransport> transport, Timeouts timeouts)
    : transport_(std::move(transport)), timeouts_(timeouts) {}

PortalPaste::~PortalPaste() {
    // The connection goes with the driver: the portal treats a client
    // vanishing from the bus as closing all of its sessions.
    if (transport_ != nullptr) {
        transport_->Close();
    }
}

void PortalPaste::Reset() {
    DropSession();
    connected_ = false;
    if (transport_ != nullptr) {
        transport_->Close();
    }
}

bool PortalPaste::SessionWasClosed() {
    std::lock_guard<std::mutex> lock(mutex_);
    return session_closed_;
}

std::string PortalPaste::NextToken(const char* prefix) {
    // Unique per request and not guessable: the process, a counter and
    // random bits (object path elements allow [A-Za-z0-9_]).
    static std::random_device random;
    return std::string(prefix) + Hex(static_cast<std::uint64_t>(::getpid())) + "_" +
           Hex(++token_counter_) + "_" + Hex(random());
}

bool PortalPaste::ConnectAndSubscribe() {
    if (connected_) {
        return true;
    }
    if (transport_ == nullptr || !transport_->Connect()) {
        failure_ = PortalFailure::NoTransport;
        return false;
    }
    if (!transport_->HasRemoteDesktop()) {
        failure_ = PortalFailure::PortalAbsent;
        transport_->Close();
        return false;
    }
    // Before any request is made: a Response can precede the reply of the
    // call that triggered it.
    if (!transport_->Subscribe(kRequestInterface, kResponseMember,
                               [this](DbusArgReader& args) { OnResponse(args); }) ||
        !transport_->Subscribe(kSessionInterface, kClosedMember,
                               [this](DbusArgReader& args) { OnClosed(args); })) {
        failure_ = PortalFailure::CallFailed;
        transport_->Close();
        return false;
    }
    connected_ = true;
    return true;
}

bool PortalPaste::CallRequest(const char* member, const std::string& token,
                              const lwf::dbus::DbusArgAppender& append, std::string& request) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_tokens_.insert(token);
    }
    std::string returned;
    const DbusCallResult result = transport_->Call(
        kPortalObjectPath, kRemoteDesktopInterface, member, timeouts_.call_ms, append,
        [&returned](DbusArgReader& reply) { reply.ReadObjectPath(returned); });
    if (!result.ok) {
        Warn(std::string(member) + " failed: " + Describe(result));
        return false;
    }
    // The handle comes from the portal: validated before it is waited on
    // or called.
    if (!lwf::dbus::IsValidObjectPath(returned)) {
        Warn(std::string(member) + " returned no valid request handle: " +
             lwf::dbus::SanitizeBusText(returned));
        return false;
    }
    request = returned;
    return true;
}

void PortalPaste::ReadResults(DbusArgReader& dict, PortalResponse& response) {
    // Keys the driver does not use are left unread; a used key of another
    // type marks the response malformed instead of being guessed at.
    while (!dict.AtEnd() && !dict.Failed()) {
        dict.ReadDictEntry([&response](DbusArgReader& entry) {
            std::string key;
            if (!entry.ReadString(key, kMaxResultKeyBytes)) {
                response.malformed = true;
                return;
            }
            entry.ReadVariant([&response, &key](DbusArgReader& value) {
                if (key == "session_handle") {
                    // Documented as a string holding an object path; an
                    // object path is accepted as the corrected form.
                    if (value.ArgType() == DBUS_TYPE_OBJECT_PATH) {
                        response.has_session_handle = value.ReadObjectPath(response.session_handle);
                    } else {
                        response.has_session_handle = value.ReadString(response.session_handle);
                    }
                    if (!response.has_session_handle) {
                        response.malformed = true;
                    }
                } else if (key == "devices") {
                    response.has_devices = value.ReadUInt32(response.devices);
                    if (!response.has_devices) {
                        response.malformed = true;
                    }
                }
            });
        });
    }
}

void PortalPaste::OnResponse(DbusArgReader& args) {
    // Runs on the dispatch thread: nothing beyond the guarded state is
    // touched, and the body is parsed into a plain record for the driver.
    const std::string path = args.Path();
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_tokens_.count(LastPathElement(path)) == 0) {
        return;  // another client's request: a broadcast the bus also delivered here
    }
    PortalResponse response;
    if (!args.ReadUInt32(response.code)) {
        response.malformed = true;
    }
    args.ReadArray([&response](DbusArgReader& dict) { ReadResults(dict, response); });
    if (args.Failed()) {
        response.malformed = true;
    }
    // The first Response for a request is the one; a second is ignored.
    responses_.emplace(path, response);
    changed_.notify_all();
}

void PortalPaste::OnClosed(DbusArgReader& args) {
    const std::string path = args.Path();
    std::lock_guard<std::mutex> lock(mutex_);
    if (path != watched_session_) {
        return;
    }
    session_closed_ = true;
    changed_.notify_all();
}

bool PortalPaste::WaitResponse(const std::string& request, int timeout_ms,
                               PortalResponse& response) {
    std::unique_lock<std::mutex> lock(mutex_);
    const bool arrived =
        changed_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                          [this, &request] { return responses_.count(request) != 0; });
    if (!arrived) {
        lock.unlock();
        failure_ = PortalFailure::Timeout;
        // Best effort: the dialog of the abandoned request goes away.
        transport_->Call(request, kRequestInterface, "Close", timeouts_.call_ms, nullptr, nullptr);
        return false;
    }
    response = responses_[request];
    responses_.erase(request);
    pending_tokens_.erase(LastPathElement(request));
    if (response.malformed) {
        failure_ = PortalFailure::CallFailed;
        return false;
    }
    return true;
}

// The Response code as a failure (None for success).
PortalFailure FailureForCode(std::uint32_t code) {
    if (code == kResponseSuccess) {
        return PortalFailure::None;
    }
    if (code == kResponseCancelled) {
        return PortalFailure::Denied;
    }
    return PortalFailure::EndedOther;
}

bool PortalPaste::EnsureSession() {
    if (session_ready_) {
        if (!SessionWasClosed()) {
            return true;
        }
        lwf::Log::Info("wayland paste: portal: the session was closed; creating a new one");
        DropSession();
    }
    if (!ConnectAndSubscribe()) {
        return false;  // failure_ is set
    }

    // CreateSession: the options carry the tokens of the request and of
    // the session, so both paths end in a name this process chose.
    const std::string create_token = NextToken("lwf_r_");
    const std::string session_token = NextToken("lwf_s_");
    std::string request;
    if (!CallRequest("CreateSession", create_token,
                     [this, &create_token, &session_token](DbusArgWriter& args) {
                         args.WriteArray("{sv}", [&create_token, &session_token](DbusArgWriter& dict) {
                             AddStringOption(dict, "handle_token", create_token);
                             AddStringOption(dict, "session_handle_token", session_token);
                         });
                     },
                     request)) {
        failure_ = PortalFailure::CallFailed;
        Reset();
        return false;
    }
    PortalResponse response;
    if (!WaitResponse(request, timeouts_.request_ms, response)) {
        Reset();
        return false;
    }
    failure_ = FailureForCode(response.code);
    if (failure_ == PortalFailure::None &&
        (!response.has_session_handle || !lwf::dbus::IsValidObjectPath(response.session_handle))) {
        failure_ = PortalFailure::NoSessionHandle;
    }
    if (failure_ != PortalFailure::None) {
        Reset();
        return false;
    }
    session_handle_ = response.session_handle;

    // SelectDevices: the keyboard only.
    const std::string devices_token = NextToken("lwf_d_");
    if (!CallRequest("SelectDevices", devices_token,
                     [&devices_token, this](DbusArgWriter& args) {
                         args.WriteObjectPath(session_handle_);
                         args.WriteArray("{sv}", [&devices_token](DbusArgWriter& dict) {
                             AddStringOption(dict, "handle_token", devices_token);
                             AddUint32Option(dict, "types", kDeviceKeyboard);
                         });
                     },
                     request)) {
        failure_ = PortalFailure::CallFailed;
        Reset();
        return false;
    }
    if (!WaitResponse(request, timeouts_.request_ms, response)) {
        Reset();
        return false;
    }
    failure_ = FailureForCode(response.code);
    if (failure_ != PortalFailure::None) {
        Reset();
        return false;
    }

    // Start: no window to parent the dialog to - the documented value for
    // a caller without a window handle is the empty string.
    const std::string start_token = NextToken("lwf_t_");
    if (!CallRequest("Start", start_token,
                     [&start_token, this](DbusArgWriter& args) {
                         args.WriteObjectPath(session_handle_);
                         args.WriteString("");
                         args.WriteArray("{sv}", [&start_token](DbusArgWriter& dict) {
                             AddStringOption(dict, "handle_token", start_token);
                         });
                     },
                     request)) {
        failure_ = PortalFailure::CallFailed;
        Reset();
        return false;
    }
    if (!WaitResponse(request, timeouts_.dialog_ms, response)) {
        Reset();
        return false;
    }
    failure_ = FailureForCode(response.code);
    if (failure_ == PortalFailure::None && response.has_devices &&
        (response.devices & kDeviceKeyboard) == 0) {
        failure_ = PortalFailure::NoKeyboard;
    }
    if (failure_ != PortalFailure::None) {
        Reset();
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        watched_session_ = session_handle_;
        session_closed_ = false;
    }
    session_ready_ = true;
    failure_ = PortalFailure::None;
    return true;
}

bool PortalPaste::NotifyKeysym(const ChordKey& key) {
    const std::string handle = session_handle_;
    const DbusCallResult result = transport_->Call(
        handle, kRemoteDesktopInterface, "NotifyKeyboardKeysym", timeouts_.call_ms,
        [&handle, &key](DbusArgWriter& args) {
            // The session handle as an object path (the method's type), an
            // empty options dictionary, then the key.
            args.WriteObjectPath(handle);
            args.WriteArray("{sv}", [](DbusArgWriter&) {});
            args.WriteInt32(key.keysym);
            args.WriteUInt32(key.state);
        },
        nullptr);
    if (!result.ok) {
        Warn("NotifyKeyboardKeysym failed: " + Describe(result));
        return false;
    }
    return true;
}

bool PortalPaste::PasteChord() {
    failure_ = PortalFailure::None;
    if (!EnsureSession()) {
        return false;
    }
    for (const ChordKey& key : lwf::waylandpaste::PasteChord()) {
        if (!NotifyKeysym(key)) {
            failure_ = PortalFailure::CallFailed;
            Reset();
            return false;
        }
    }
    if (SessionWasClosed()) {
        // The portal ended the session while the chord was being sent: the
        // last events may not have arrived, so this is not a paste. The
        // next one creates a new session.
        failure_ = PortalFailure::SessionClosed;
        Reset();
        return false;
    }
    lwf::Log::Debug("wayland paste: pasted via portal");
    return true;
}

void PortalPaste::DropSession() {
    session_ready_ = false;
    session_handle_.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    watched_session_.clear();
    session_closed_ = false;
    responses_.clear();
    pending_tokens_.clear();
}

}  // namespace lwf::waylandpaste
