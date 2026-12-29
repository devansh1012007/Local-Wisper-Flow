// Issue #82: the `portal` Wayland paste backend against the XDG Desktop
// Portal RemoteDesktop API - first against a fake transport that encodes
// every call through real libdbus messages (so the argument shapes are the
// ones the bus would carry), then against a stand-in portal exported on a
// real private session bus (run under dbus-run-session; the live cases skip
// without one, like the tray's).

#include <doctest/doctest.h>
#include "test_env.h"

#include "core/Log.h"
#include "os/LinuxDbus.h"
#include "os/LinuxNotifier.h"
#include "os/LinuxPortalPaste.h"
#include "os/LinuxTextInjector.h"
#include "os/LinuxWaylandPaste.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <dbus/dbus.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using lwf::dbus::DbusArgReader;
using lwf::dbus::DbusArgWriter;
using lwf::dbus::DbusCallResult;
using lwf::dbus::DbusSignalHandler;
using lwf::waylandpaste::Backend;
using lwf::waylandpaste::PortalFailure;
using lwf::waylandpaste::PortalPaste;
using lwf::waylandpaste::PortalTransport;

namespace {

constexpr char kRequestPathPrefix[] = "/org/freedesktop/portal/desktop/request/1_0/";
constexpr char kSessionPathPrefix[] = "/org/freedesktop/portal/desktop/session/1_0/";

// ---- helpers over libdbus messages ------------------------------------------

using MessagePtr = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;

// Reads an a{sv} into string and uint32 maps; other value types are skipped.
struct Options {
    std::map<std::string, std::string> strings;
    std::map<std::string, std::uint32_t> uints;
    std::size_t entries = 0;
};

Options ReadOptions(DbusArgReader& array) {
    Options options;
    while (!array.AtEnd()) {
        array.ReadDictEntry([&options](DbusArgReader& entry) {
            std::string key;
            if (!entry.ReadString(key)) {
                return;
            }
            ++options.entries;
            entry.ReadVariant([&options, &key](DbusArgReader& value) {
                if (value.ArgType() == DBUS_TYPE_STRING) {
                    std::string text;
                    if (value.ReadString(text)) {
                        options.strings[key] = text;
                    }
                } else if (value.ArgType() == DBUS_TYPE_UINT32) {
                    std::uint32_t number = 0;
                    if (value.ReadUInt32(number)) {
                        options.uints[key] = number;
                    }
                }
            });
        });
    }
    return options;
}

// What one method call to the portal carried, decoded from the encoded body.
struct RecordedCall {
    std::string path;
    std::string interface;
    std::string member;
    std::string signature;
    std::string request_token;   // options handle_token
    std::string session_token;   // CreateSession options session_handle_token
    std::string session_handle;  // the leading object path argument
    std::string parent_window;   // Start
    std::uint32_t types = 0;     // SelectDevices
    bool has_types = false;
    std::size_t option_entries = 0;
    std::int32_t keysym = 0;     // NotifyKeyboardKeysym
    std::uint32_t state = 0;
};

// Decodes the body by member; every read is type-checked by the wrapper.
RecordedCall Decode(const RecordedCall& what, DBusMessage* message) {
    RecordedCall call = what;
    DbusArgReader reader(message);
    if (what.member == "CreateSession") {
        reader.ReadArray([&call](DbusArgReader& array) {
            const Options options = ReadOptions(array);
            call.request_token = options.strings.count("handle_token") != 0
                                     ? options.strings.at("handle_token")
                                     : "";
            call.session_token = options.strings.count("session_handle_token") != 0
                                     ? options.strings.at("session_handle_token")
                                     : "";
            call.option_entries = options.entries;
        });
    } else if (what.member == "SelectDevices") {
        reader.ReadObjectPath(call.session_handle);
        reader.ReadArray([&call](DbusArgReader& array) {
            const Options options = ReadOptions(array);
            call.request_token = options.strings.count("handle_token") != 0
                                     ? options.strings.at("handle_token")
                                     : "";
            call.has_types = options.uints.count("types") != 0;
            call.types = call.has_types ? options.uints.at("types") : 0;
            call.option_entries = options.entries;
        });
    } else if (what.member == "Start") {
        reader.ReadObjectPath(call.session_handle);
        reader.ReadString(call.parent_window);
        reader.ReadArray([&call](DbusArgReader& array) {
            const Options options = ReadOptions(array);
            call.request_token = options.strings.count("handle_token") != 0
                                     ? options.strings.at("handle_token")
                                     : "";
            call.option_entries = options.entries;
        });
    } else if (what.member == "NotifyKeyboardKeysym") {
        reader.ReadObjectPath(call.session_handle);
        reader.ReadArray([&call](DbusArgReader& array) {
            const Options options = ReadOptions(array);
            call.option_entries = options.entries;
        });
        reader.ReadInt32(call.keysym);
        reader.ReadUInt32(call.state);
    }
    return call;
}

// A Response signal as the portal emits it, handed to a handler.
void DeliverResponse(const DbusSignalHandler& handler, const std::string& path,
                     std::uint32_t code,
                     const std::map<std::string, std::string>& strings = {},
                     const std::map<std::string, std::uint32_t>& uints = {}) {
    MessagePtr signal(dbus_message_new_signal(path.c_str(), lwf::waylandpaste::kRequestInterface,
                                              lwf::waylandpaste::kResponseMember),
                      dbus_message_unref);
    REQUIRE(signal != nullptr);
    DbusArgWriter writer(signal.get());
    REQUIRE(writer.WriteUInt32(code));
    REQUIRE(writer.WriteArray("{sv}",
                              [&strings, &uints](DbusArgWriter& dict) {
                                  for (const auto& item : strings) {
                                      dict.WriteDictEntry([&item](DbusArgWriter& entry) {
                                          entry.WriteString(item.first);
                                          entry.WriteVariant("s", [&item](DbusArgWriter& v) {
                                              v.WriteString(item.second);
                                          });
                                      });
                                  }
                                  for (const auto& item : uints) {
                                      dict.WriteDictEntry([&item](DbusArgWriter& entry) {
                                          entry.WriteString(item.first);
                                          entry.WriteVariant("u", [&item](DbusArgWriter& v) {
                                              v.WriteUInt32(item.second);
                                          });
                                      });
                                  }
                              }));
    DbusArgReader args(signal.get());
    handler(args);
}

void DeliverClosed(const DbusSignalHandler& handler, const std::string& path) {
    MessagePtr signal(dbus_message_new_signal(path.c_str(), lwf::waylandpaste::kSessionInterface,
                                              lwf::waylandpaste::kClosedMember),
                      dbus_message_unref);
    REQUIRE(signal != nullptr);
    DbusArgWriter writer(signal.get());
    REQUIRE(writer.WriteArray("{sv}", [](DbusArgWriter&) {}));
    DbusArgReader args(signal.get());
    handler(args);
}

// ---- the fake transport ------------------------------------------------------

// Scripted behaviour per request step.
struct FakeScript {
    bool connect_ok = true;
    bool remote_desktop = true;
    bool subscribe_ok = true;
    // Response code of each request (0 success, 1 cancelled, 2 other) and
    // whether the Response is delivered at all; `immediate` delivers it
    // inside the call (before the reply is read), otherwise a later
    // DeliverResponse() does (the dialog case).
    std::uint32_t create_code = 0;
    std::uint32_t devices_code = 0;
    std::uint32_t start_code = 0;
    bool create_response = true;
    bool devices_response = true;
    bool start_response = true;
    bool create_immediate = true;
    bool start_immediate = true;
    // Another client's broadcast Response (a failure, on a foreign request
    // path) is delivered inside the Start call, before the real Response.
    bool foreign_response_before_start = false;
    bool devices_immediate = true;
    std::uint32_t granted_devices = 1;
    bool start_reports_devices = true;
    // Malformed answers the driver must refuse.
    bool create_reply_without_handle = false;
    std::string session_handle_override;  // "" = a well-formed handle
};

class FakePortal : public PortalTransport {
public:
    explicit FakePortal(FakeScript script) : script_(script) {}
    ~FakePortal() override {
        for (std::thread& thread : delivery_threads_) {
            thread.join();
        }
    }
    FakePortal(const FakePortal&) = delete;
    FakePortal& operator=(const FakePortal&) = delete;

    bool Connect() override {
        ++connects;
        return script_.connect_ok;
    }
    bool HasRemoteDesktop() override {
        ++introspections;
        return script_.remote_desktop;
    }
    bool Subscribe(const std::string& interface, const std::string& member,
                   const DbusSignalHandler& handler) override {
        ++subscriptions;
        if (!script_.subscribe_ok) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        handlers_[interface + "." + member] = handler;
        return true;
    }
    DbusCallResult Call(const std::string& path, const std::string& interface,
                        const std::string& member, int, const lwf::dbus::DbusArgAppender& append,
                        const lwf::dbus::DbusReplyReader& read_reply) override {
        MessagePtr call(dbus_message_new_method_call(lwf::waylandpaste::kPortalBusName,
                                                     path.c_str(), interface.c_str(), member.c_str()),
                        dbus_message_unref);
        if (append) {
            DbusArgWriter writer(call.get());
            append(writer);
        }
        RecordedCall what;
        what.path = path;
        what.interface = interface;
        what.member = member;
        RecordedCall recorded = Decode(what, call.get());
        recorded.signature = dbus_message_get_signature(call.get());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            calls_.push_back(recorded);
        }
        // A bare message carries the reply body: a method_return of a call
        // that never travelled (no reply serial) trips a libdbus assertion.
        MessagePtr reply(dbus_message_new(DBUS_MESSAGE_TYPE_METHOD_RETURN), dbus_message_unref);
        DbusArgWriter body(reply.get());
        DbusSignalHandler response_handler;
        std::string request_path;
        std::string session_path;
        if (member == "CreateSession") {
            std::string session_handle = kSessionPathPrefix + recorded.session_token;
            if (!script_.session_handle_override.empty()) {
                session_handle = script_.session_handle_override;
            }
            session_path = session_handle;
            request_path = kRequestPathPrefix + recorded.request_token;
            if (!script_.create_reply_without_handle) {
                REQUIRE(body.WriteObjectPath(request_path));
            }
            if (script_.create_response && script_.create_immediate) {
                response_handler = Handler(lwf::waylandpaste::kRequestInterface,
                                           lwf::waylandpaste::kResponseMember);
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                pending_create_ = PendingResponse{request_path, script_.create_code, session_handle};
            }
        } else if (member == "SelectDevices") {
            request_path = kRequestPathPrefix + recorded.request_token;
            REQUIRE(body.WriteObjectPath(request_path));
            if (script_.devices_response && script_.devices_immediate) {
                response_handler = Handler(lwf::waylandpaste::kRequestInterface,
                                           lwf::waylandpaste::kResponseMember);
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                pending_devices_ = PendingResponse{request_path, script_.devices_code, ""};
            }
        } else if (member == "Start") {
            request_path = kRequestPathPrefix + recorded.request_token;
            REQUIRE(body.WriteObjectPath(request_path));
            if (script_.foreign_response_before_start) {
                EmitForeignResponse(2);
            }
            if (script_.start_response && script_.start_immediate) {
                response_handler = Handler(lwf::waylandpaste::kRequestInterface,
                                           lwf::waylandpaste::kResponseMember);
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                pending_start_ = PendingResponse{request_path, script_.start_code, ""};
            }
        }
        if (read_reply) {
            DbusArgReader reader(reply.get());
            read_reply(reader);
        }
        if (response_handler) {
            // The Response precedes the reply the driver reads: the race the
            // pre-call subscription exists for.
            if (member == "CreateSession") {
                DeliverResponse(response_handler, request_path, script_.create_code,
                                {{"session_handle", session_path}});
            } else if (member == "SelectDevices") {
                DeliverResponse(response_handler, request_path, script_.devices_code);
            } else if (member == "Start") {
                DeliverStartResponse(response_handler, request_path);
            }
        }
        DbusCallResult result;
        result.ok = true;
        return result;
    }
    void Close() override {
        ++closes;
        std::lock_guard<std::mutex> lock(mutex_);
        handlers_.clear();
    }

    // ---- the test's controls ----
    // Delivers the CreateSession Response now (the dialog-style ordering).
    void DeliverCreateResponse() {
        PendingResponse pending;
        DbusSignalHandler handler;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending = pending_create_;
            handler = Handler(lwf::waylandpaste::kRequestInterface,
                              lwf::waylandpaste::kResponseMember);
        }
        REQUIRE(handler);
        DeliverResponse(handler, pending.path, pending.code, {{"session_handle", pending.extra}});
    }
    void DeliverStartResponse() {
        DbusSignalHandler handler;
        std::string path;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            path = pending_start_.path;
            handler = Handler(lwf::waylandpaste::kRequestInterface,
                              lwf::waylandpaste::kResponseMember);
        }
        REQUIRE(handler);
        DeliverStartResponse(handler, path);
    }
    // Delivers on another thread after a delay, as a portal that waits for
    // the user would; the thread is joined by the destructor.
    void DeliverStartResponseLater(int delay_ms) {
        delivery_threads_.emplace_back([this, delay_ms] {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
            DeliverStartResponse();
        });
    }
    void EmitClosed(const std::string& session_path) {
        DbusSignalHandler handler = Handler(lwf::waylandpaste::kSessionInterface,
                                            lwf::waylandpaste::kClosedMember);
        REQUIRE(handler);
        DeliverClosed(handler, session_path);
    }
    // A Response for a request this driver never made: another client's.
    void DeliverDevicesResponse() {
        PendingResponse pending;
        DbusSignalHandler handler;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending = pending_devices_;
            handler = Handler(lwf::waylandpaste::kRequestInterface, lwf::waylandpaste::kResponseMember);
        }
        REQUIRE(handler);
        DeliverResponse(handler, pending.path, pending.code);
    }
    void EmitForeignResponse(std::uint32_t code) {
        DbusSignalHandler handler = Handler(lwf::waylandpaste::kRequestInterface,
                                            lwf::waylandpaste::kResponseMember);
        REQUIRE(handler);
        DeliverResponse(handler, std::string(kRequestPathPrefix) + "someone_elses_token", code);
    }
    std::vector<RecordedCall> calls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }
    std::vector<RecordedCall> calls_for(const std::string& member) const {
        std::vector<RecordedCall> found;
        for (const RecordedCall& call : calls()) {
            if (call.member == member) {
                found.push_back(call);
            }
        }
        return found;
    }
    // Waits until the driver made `member` calls.
    bool WaitForCall(const std::string& member, int timeout_ms = 2000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (!calls_for(member).empty()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    void set_start_response(bool on) { script_.start_response = on; }
    int connects = 0;
    int introspections = 0;
    int subscriptions = 0;
    int closes = 0;

private:
    struct PendingResponse {
        std::string path;
        std::uint32_t code = 0;
        std::string extra;
    };
    DbusSignalHandler Handler(const std::string& interface, const std::string& member) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = handlers_.find(interface + "." + member);
        return it != handlers_.end() ? it->second : nullptr;
    }
    void DeliverStartResponse(const DbusSignalHandler& handler, const std::string& path) {
        std::map<std::string, std::uint32_t> uints;
        if (script_.start_reports_devices) {
            uints["devices"] = script_.granted_devices;
        }
        DeliverResponse(handler, path, script_.start_code, {}, uints);
    }

    FakeScript script_;
    mutable std::mutex mutex_;
    std::map<std::string, DbusSignalHandler> handlers_;
    std::vector<RecordedCall> calls_;
    PendingResponse pending_create_;
    PendingResponse pending_devices_;
    PendingResponse pending_start_;
    std::vector<std::thread> delivery_threads_;
};

// Short waits for the fake: nothing here should ever wait a second.
PortalPaste::Timeouts FastTimeouts() {
    PortalPaste::Timeouts timeouts;
    timeouts.call_ms = 1000;
    timeouts.request_ms = 200;
    timeouts.dialog_ms = 200;
    return timeouts;
}



}  // namespace

// ---- happy path: the sequence and the exact message shapes -----------------

std::string SessionPathOf(const FakePortal& fake) {
    return kSessionPathPrefix + fake.calls_for("CreateSession")[0].session_token;
}

TEST_CASE("portal paste sends CreateSession, SelectDevices, Start and the chord with the documented shapes") {
    FakeScript script;
    FakePortal* fake = new FakePortal(script);
    PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
    CHECK(paste.PasteChord());
    CHECK(paste.LastFailure() == PortalFailure::None);
    CHECK(paste.SessionReady());
    CHECK(fake->connects == 1);
    CHECK(fake->introspections == 1);
    CHECK(fake->subscriptions == 2);  // Response and Closed, before the first request

    const std::vector<RecordedCall> calls = fake->calls();
    REQUIRE(calls.size() == 7);
    CHECK(calls[0].member == "CreateSession");
    CHECK(calls[0].signature == "a{sv}");
    CHECK(calls[0].option_entries == 2);
    CHECK_FALSE(calls[0].request_token.empty());
    CHECK_FALSE(calls[0].session_token.empty());
    CHECK(calls[0].request_token != calls[0].session_token);
    CHECK(calls[1].member == "SelectDevices");
    CHECK(calls[1].signature == "oa{sv}");
    CHECK(calls[1].session_handle == SessionPathOf(*fake));
    CHECK(calls[1].has_types);
    CHECK(calls[1].types == 1);  // KEYBOARD
    CHECK(calls[2].member == "Start");
    CHECK(calls[2].signature == "osa{sv}");
    CHECK(calls[2].session_handle == SessionPathOf(*fake));
    CHECK(calls[2].parent_window == "");  // no window to parent the dialog to
    CHECK(calls[0].request_token != calls[1].request_token);
    CHECK(calls[1].request_token != calls[2].request_token);
    const std::vector<lwf::waylandpaste::ChordKey>& chord = lwf::waylandpaste::PasteChord();
    for (std::size_t i = 0; i < 4; ++i) {
        const RecordedCall& key = calls[3 + i];
        CHECK(key.member == "NotifyKeyboardKeysym");
        CHECK(key.interface == lwf::waylandpaste::kRemoteDesktopInterface);
        CHECK(key.signature == "oa{sv}iu");
        CHECK(key.session_handle == SessionPathOf(*fake));
        CHECK(key.option_entries == 0);  // an empty options dictionary
        CHECK(key.keysym == chord[i].keysym);
        CHECK(key.state == chord[i].state);
    }
    // Every request went to the portal object; the key events to the session.
    CHECK(calls[0].path == lwf::waylandpaste::kPortalObjectPath);
    CHECK(calls[3].path == SessionPathOf(*fake));

    // The started session is kept: the next paste sends the chord only.
    CHECK(paste.PasteChord());
    CHECK(fake->calls_for("CreateSession").size() == 1);
    CHECK(fake->calls_for("NotifyKeyboardKeysym").size() == 8);
}

TEST_CASE("portal paste: a cancelled dialog, an ended request and a keyboard-less grant are failures without keys") {
    struct Case {
        std::uint32_t start_code;
        std::uint32_t devices;
        bool report_devices;
        PortalFailure expected;
    };
    const Case cases[] = {
        {1, 1, true, PortalFailure::Denied},          // the user cancelled
        {2, 1, true, PortalFailure::EndedOther},      // ended some other way
        {0, 2, true, PortalFailure::NoKeyboard},      // pointer only
        {0, 3, true, PortalFailure::None},            // keyboard among others
    };
    for (const Case& item : cases) {
        CAPTURE(item.start_code);
        CAPTURE(item.devices);
        FakeScript script;
        script.start_code = item.start_code;
        script.granted_devices = item.devices;
        script.start_reports_devices = item.report_devices;
        FakePortal* fake = new FakePortal(script);
        PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
        CHECK(paste.PasteChord() == (item.expected == PortalFailure::None));
        CHECK(paste.LastFailure() == item.expected);
        CHECK(paste.SessionReady() == (item.expected == PortalFailure::None));
        const std::size_t keys = fake->calls_for("NotifyKeyboardKeysym").size();
        CHECK(keys == (item.expected == PortalFailure::None ? 4 : 0));
        if (item.expected != PortalFailure::None) {
            CHECK(fake->closes >= 1);  // the failed attempt dropped the connection
        }
    }
}

TEST_CASE("portal paste: no bus, an absent portal and a refused subscription fail before any request") {
    {
        FakeScript script;
        script.connect_ok = false;
        FakePortal* fake = new FakePortal(script);
        PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
        CHECK_FALSE(paste.PasteChord());
        CHECK(paste.LastFailure() == PortalFailure::NoTransport);
        CHECK(fake->calls().empty());
    }
    {
        FakeScript script;
        script.remote_desktop = false;
        FakePortal* fake = new FakePortal(script);
        PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
        CHECK_FALSE(paste.PasteChord());
        CHECK(paste.LastFailure() == PortalFailure::PortalAbsent);
        CHECK(fake->calls().empty());
        CHECK(fake->closes == 1);
    }
    {
        FakeScript script;
        script.subscribe_ok = false;
        FakePortal* fake = new FakePortal(script);
        PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
        CHECK_FALSE(paste.PasteChord());
        CHECK(paste.LastFailure() == PortalFailure::CallFailed);
        CHECK(fake->calls().empty());  // no request without the Response subscription
    }
}

TEST_CASE("portal paste: a request without a Response times out, closes the request and recovers") {
    FakeScript script;
    script.start_response = false;
    FakePortal* fake = new FakePortal(script);
    PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
    const auto started = std::chrono::steady_clock::now();
    CHECK_FALSE(paste.PasteChord());
    CHECK(paste.LastFailure() == PortalFailure::Timeout);
    CHECK(std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(200));
    CHECK_FALSE(paste.SessionReady());
    CHECK(fake->calls_for("NotifyKeyboardKeysym").empty());
    // The abandoned request's dialog is dismissed: Request.Close on it.
    const std::vector<RecordedCall> closes = fake->calls_for("Close");
    REQUIRE(closes.size() == 1);
    CHECK(closes[0].interface == lwf::waylandpaste::kRequestInterface);
    CHECK(closes[0].path == kRequestPathPrefix + fake->calls_for("Start")[0].request_token);

    // The portal answers next time: a new session, through a new connection.
    fake->set_start_response(true);
    CHECK(paste.PasteChord());
    CHECK(fake->connects == 2);
    CHECK(fake->calls_for("CreateSession").size() == 2);
    CHECK(fake->calls_for("NotifyKeyboardKeysym").size() == 4);
}

TEST_CASE("portal paste: a malformed reply or result is refused, never guessed at") {
    {
        // CreateSession's reply carries no object path.
        FakeScript script;
        script.create_reply_without_handle = true;
        FakePortal* fake = new FakePortal(script);
        PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
        CHECK_FALSE(paste.PasteChord());
        CHECK(paste.LastFailure() == PortalFailure::CallFailed);
        CHECK(fake->calls_for("SelectDevices").empty());
    }
    {
        // The session handle is not an object path.
        FakeScript script;
        script.session_handle_override = "not an object path";
        FakePortal* fake = new FakePortal(script);
        PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
        CHECK_FALSE(paste.PasteChord());
        CHECK(paste.LastFailure() == PortalFailure::NoSessionHandle);
        CHECK(fake->calls_for("SelectDevices").empty());
    }
}

TEST_CASE("portal paste: a closed session is replaced on the next paste") {
    FakeScript script;
    FakePortal* fake = new FakePortal(script);
    PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
    REQUIRE(paste.PasteChord());
    REQUIRE(paste.SessionReady());
    fake->EmitClosed(SessionPathOf(*fake));
    CHECK(paste.PasteChord());
    CHECK(fake->calls_for("CreateSession").size() == 2);
    CHECK(fake->calls_for("NotifyKeyboardKeysym").size() == 8);
    CHECK(fake->connects == 1);  // the connection itself stays
}

TEST_CASE("portal paste: another client's Response never answers this request") {
    FakeScript script;
    // Another client's broadcast Response - a failure, on a request path
    // that is not this driver's - arrives while the driver is about to wait
    // for its own Start response. It must not be taken as the answer: the
    // real response (success) is, and the chord goes to the driver's own
    // session. A driver that kept "the latest Response" would fail here.
    script.foreign_response_before_start = true;
    FakePortal* fake = new FakePortal(script);
    PortalPaste paste(std::unique_ptr<PortalTransport>(fake), FastTimeouts());
    CHECK(paste.PasteChord());
    CHECK(paste.LastFailure() == PortalFailure::None);
    CHECK(fake->calls_for("CreateSession").size() == 1);
    CHECK(fake->calls_for("NotifyKeyboardKeysym").size() == 4);
    CHECK(fake->calls_for("SelectDevices")[0].session_handle == SessionPathOf(*fake));
}

// ---- the stand-in portal on a private session bus ---------------------------

namespace {

// Records every RemoteDesktop method and key event the stand-in received.
struct StandInLog {
    std::mutex mutex;
    int create_sessions = 0;
    int select_devices = 0;
    int starts = 0;
    std::vector<std::pair<std::int32_t, std::uint32_t>> keys;  // keysym, state
    std::vector<std::string> parent_windows;
    std::vector<std::uint32_t> types;
    std::string session_handle;
};

// A stand-in org.freedesktop.portal.Desktop on the wrapper: introspection
// naming (or not naming) RemoteDesktop, the three request methods and
// NotifyKeyboardKeysym, emitting Response on the request paths and Closed
// on demand. Built on the wrapper like the tray's stand-in watcher.
class StandInPortal {
public:
    explicit StandInPortal(StandInLog& log) : log_(log) {}
    ~StandInPortal() { Stop(); }
    StandInPortal(const StandInPortal&) = delete;
    StandInPortal& operator=(const StandInPortal&) = delete;

    bool Start(bool offer_remote_desktop = true) {
        if (!bus_) {
            bus_ = std::make_unique<lwf::dbus::SessionBus>();
        }
        if (!bus_->Connect() || !bus_->RequestName(lwf::waylandpaste::kPortalBusName)) {
            bus_->Shutdown();
            return false;
        }
        offer_remote_desktop_ = offer_remote_desktop;
        lwf::dbus::DbusInterface introspectable;
        introspectable.name = "org.freedesktop.DBus.Introspectable";
        introspectable.methods["Introspect"] = [this](DbusArgReader&, DbusArgWriter& reply) {
            reply.WriteString(IntrospectionXml());
            return lwf::dbus::DbusMethodResult::Ok();
        };
        lwf::dbus::DbusInterface remote_desktop;
        remote_desktop.name = lwf::waylandpaste::kRemoteDesktopInterface;
        remote_desktop.methods["CreateSession"] = [this](DbusArgReader& args, DbusArgWriter& reply) {
            return OnCreateSession(args, reply);
        };
        remote_desktop.methods["SelectDevices"] = [this](DbusArgReader& args, DbusArgWriter& reply) {
            return OnSelectDevices(args, reply);
        };
        remote_desktop.methods["Start"] = [this](DbusArgReader& args, DbusArgWriter& reply) {
            return OnStart(args, reply);
        };
        remote_desktop.methods["NotifyKeyboardKeysym"] = [this](DbusArgReader& args,
                                                                DbusArgWriter&) {
            return OnNotifyKeysym(args);
        };
        remote_desktop_ = remote_desktop;
        if (!bus_->ExportObject(lwf::waylandpaste::kPortalObjectPath, {introspectable, remote_desktop})) {
            return false;
        }
        // The session object answers Session.Close; its path is per session.
        return true;
    }
    void Stop() {
        if (bus_) {
            bus_->Shutdown();
        }
    }

    // Scripted answers.
    void SetStartCode(std::uint32_t code) { start_code_.store(code); }
    void SetCreateCode(std::uint32_t code) { create_code_.store(code); }
    void SetGrantedDevices(std::uint32_t devices) { granted_devices_.store(devices); }
    // Start's Response is delayed: the user is looking at the dialog.
    void DelayStartResponse(int delay_ms) { start_delay_ms_.store(delay_ms); }
    // Start never answers.
    void SilenceStart() { start_silent_.store(true); }
    void AnswerStart() { start_silent_.store(false); }
    // Emits Closed for the current session.
    bool EmitClosed() {
        std::lock_guard<std::mutex> lock(log_.mutex);
        return bus_->EmitSignal(log_.session_handle, lwf::waylandpaste::kSessionInterface,
                                lwf::waylandpaste::kClosedMember,
                                [](DbusArgWriter& body) { body.WriteArray("{sv}", [](DbusArgWriter&) {}); });
    }
    std::string session_handle() const {
        std::lock_guard<std::mutex> lock(log_.mutex);
        return log_.session_handle;
    }
    // Waits until `count` key events arrived.
    bool WaitForKeys(std::size_t count, int timeout_ms) const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(log_.mutex);
                if (log_.keys.size() >= count) {
                    return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

private:
    static std::string IntrospectionXml(bool offer) {
        std::string xml =
            "<node>\n"
            "  <interface name=\"org.freedesktop.DBus.Introspectable\">\n"
            "    <method name=\"Introspect\">\n      <arg type=\"s\" name=\"xml_data\" direction=\"out\"/>\n"
            "    </method>\n  </interface>\n"
            "  <interface name=\"org.freedesktop.portal.FileChooser\">\n  </interface>\n";
        if (offer) {
            xml += "  <interface name=\"org.freedesktop.portal.RemoteDesktop\">\n  </interface>\n";
        }
        xml += "</node>\n";
        return xml;
    }
    std::string IntrospectionXml() const { return IntrospectionXml(offer_remote_desktop_); }

    // Registers a request object that answers Request.Close, and returns
    // the request path for a handle_token.
    std::string RegisterRequest(const std::string& token) {
        const std::string path = std::string(kRequestPathPrefix) + token;
        lwf::dbus::DbusInterface request;
        request.name = lwf::waylandpaste::kRequestInterface;
        request.methods["Close"] = [this](DbusArgReader&, DbusArgWriter&) {
            ++request_closes_;
            return lwf::dbus::DbusMethodResult::Ok();
        };
        if (exported_requests_.count(path) == 0) {
            exported_requests_.insert(path);
            bus_->ExportObject(path, {request});
        }
        return path;
    }
    bool EmitResponse(const std::string& path, std::uint32_t code,
                      const std::map<std::string, std::string>& strings,
                      const std::map<std::string, std::uint32_t>& uints) {
        return bus_->EmitSignal(
            path, lwf::waylandpaste::kRequestInterface, lwf::waylandpaste::kResponseMember,
            [&code, &strings, &uints](DbusArgWriter& body) {
                body.WriteUInt32(code);
                body.WriteArray("{sv}", [&strings, &uints](DbusArgWriter& dict) {
                    for (const auto& item : strings) {
                        dict.WriteDictEntry([&item](DbusArgWriter& entry) {
                            entry.WriteString(item.first);
                            entry.WriteVariant("s", [&item](DbusArgWriter& v) {
                                v.WriteString(item.second);
                            });
                        });
                    }
                    for (const auto& item : uints) {
                        dict.WriteDictEntry([&item](DbusArgWriter& entry) {
                            entry.WriteString(item.first);
                            entry.WriteVariant("u", [&item](DbusArgWriter& v) {
                                v.WriteUInt32(item.second);
                            });
                        });
                    }
                });
            });
    }

    lwf::dbus::DbusMethodResult OnCreateSession(DbusArgReader& args, DbusArgWriter& reply) {
        std::string request_token;
        std::string session_token;
        bool read = args.ReadArray([&](DbusArgReader& array) {
            const Options options = ReadOptions(array);
            request_token = options.strings.count("handle_token") != 0
                                ? options.strings.at("handle_token") : "";
            session_token = options.strings.count("session_handle_token") != 0
                                ? options.strings.at("session_handle_token") : "";
        });
        if (!read || request_token.empty() || session_token.empty()) {
            return lwf::dbus::DbusMethodResult::InvalidArgs(
                "CreateSession takes options with handle_token and session_handle_token");
        }
        const std::string request = RegisterRequest(request_token);
        const std::string session = std::string(kSessionPathPrefix) + session_token;
        {
            std::lock_guard<std::mutex> lock(log_.mutex);
            ++log_.create_sessions;
            log_.session_handle = session;
        }
        lwf::dbus::DbusInterface session_interface;
        session_interface.name = lwf::waylandpaste::kSessionInterface;
        session_interface.methods["Close"] = [](DbusArgReader&, DbusArgWriter&) {
            return lwf::dbus::DbusMethodResult::Ok();
        };
        // The session handle answers Session.Close and the Notify* methods.
        bus_->ExportObject(session, {session_interface, remote_desktop_});
        reply.WriteObjectPath(request);
        EmitResponse(request, create_code_.load(), {{"session_handle", session}}, {});
        return lwf::dbus::DbusMethodResult::Ok();
    }
    lwf::dbus::DbusMethodResult OnSelectDevices(DbusArgReader& args, DbusArgWriter& reply) {
        std::string session;
        std::string request_token;
        std::uint32_t types = 0;
        bool has_types = false;
        bool read = args.ReadObjectPath(session);
        read = read && args.ReadArray([&](DbusArgReader& array) {
            const Options options = ReadOptions(array);
            request_token = options.strings.count("handle_token") != 0
                                ? options.strings.at("handle_token") : "";
            has_types = options.uints.count("types") != 0;
            types = has_types ? options.uints.at("types") : 0;
        });
        if (!read || request_token.empty()) {
            return lwf::dbus::DbusMethodResult::InvalidArgs(
                "SelectDevices takes a session handle and options with handle_token");
        }
        {
            std::lock_guard<std::mutex> lock(log_.mutex);
            ++log_.select_devices;
            log_.types.push_back(types);
        }
        (void)has_types;
        const std::string request = RegisterRequest(request_token);
        reply.WriteObjectPath(request);
        EmitResponse(request, 0, {}, {});
        return lwf::dbus::DbusMethodResult::Ok();
    }
    lwf::dbus::DbusMethodResult OnStart(DbusArgReader& args, DbusArgWriter& reply) {
        std::string session;
        std::string parent_window;
        std::string request_token;
        bool read = args.ReadObjectPath(session) && args.ReadString(parent_window);
        read = read && args.ReadArray([&](DbusArgReader& array) {
            const Options options = ReadOptions(array);
            request_token = options.strings.count("handle_token") != 0
                                ? options.strings.at("handle_token") : "";
        });
        if (!read || request_token.empty()) {
            return lwf::dbus::DbusMethodResult::InvalidArgs(
                "Start takes a session handle, a parent window and options with handle_token");
        }
        {
            std::lock_guard<std::mutex> lock(log_.mutex);
            ++log_.starts;
            log_.parent_windows.push_back(parent_window);
        }
        const std::string request = RegisterRequest(request_token);
        reply.WriteObjectPath(request);
        if (start_silent_.load()) {
            return lwf::dbus::DbusMethodResult::Ok();
        }
        const int delay = start_delay_ms_.exchange(0);
        if (delay > 0) {
            std::thread([this, request, delay] {
                std::this_thread::sleep_for(std::chrono::milliseconds(delay));
                EmitResponse(request, start_code_.load(), {},
                             {{ "devices", granted_devices_.load() }});
            }).detach();
        } else {
            EmitResponse(request, start_code_.load(), {}, {{ "devices", granted_devices_.load() }});
        }
        return lwf::dbus::DbusMethodResult::Ok();
    }
    lwf::dbus::DbusMethodResult OnNotifyKeysym(DbusArgReader& args) {
        std::string session;
        std::int32_t keysym = 0;
        std::uint32_t state = 0;
        const bool read = args.ReadObjectPath(session) &&
                          args.ReadArray([](DbusArgReader&) {}) && args.ReadInt32(keysym) &&
                          args.ReadUInt32(state);
        if (!read) {
            return lwf::dbus::DbusMethodResult::InvalidArgs(
                "NotifyKeyboardKeysym takes a session handle, options, a keysym and a state");
        }
        std::lock_guard<std::mutex> lock(log_.mutex);
        log_.keys.emplace_back(keysym, state);
        return lwf::dbus::DbusMethodResult::Ok();
    }

    StandInLog& log_;
    bool offer_remote_desktop_ = true;
    std::atomic<std::uint32_t> start_code_{0};
    std::atomic<std::uint32_t> create_code_{0};
    std::atomic<std::uint32_t> granted_devices_{1};
    std::atomic<int> start_delay_ms_{0};
    std::atomic<bool> start_silent_{false};
    std::atomic<int> request_closes_{0};
    std::set<std::string> exported_requests_;
    std::unique_ptr<lwf::dbus::SessionBus> bus_;
    lwf::dbus::DbusInterface remote_desktop_;
};

class EnvOverride {
public:
    EnvOverride(const std::string& name, const std::string& value) : name_(name) {
        const char* old = std::getenv(name.c_str());
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::SetEnv(name_.c_str(), value.c_str());
    }
    ~EnvOverride() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

class FakePath {
public:
    FakePath()
        : dir_(std::filesystem::temp_directory_path() /
              ("lwf-portal-paste-bin-" + std::to_string(::getpid()))) {
        std::filesystem::create_directories(dir_);
        old_path_ = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
        lwf_test::SetEnv("PATH", dir_.c_str());
    }
    ~FakePath() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        lwf_test::SetEnv("PATH", old_path_.c_str());
    }
    FakePath(const FakePath&) = delete;
    FakePath& operator=(const FakePath&) = delete;
    void Plant(const std::string& name) {
        const std::filesystem::path script = dir_ / name;
        std::ofstream(script) << "#!/bin/sh\nexit 0\n";
        std::filesystem::permissions(script,
                                     std::filesystem::perms::owner_exec |
                                         std::filesystem::perms::group_exec |
                                         std::filesystem::perms::others_exec |
                                         std::filesystem::perms::owner_read |
                                         std::filesystem::perms::group_read |
                                         std::filesystem::perms::others_read);
    }

private:
    std::filesystem::path dir_;
    std::string old_path_;
};

// A clipboard runner that answers wl-paste/wl-copy and records toasts.
struct Harness {
    std::vector<lwf::process::Command> notifier_calls;
    mutable std::mutex mutex;

    lwf::process::Runner clipboard_runner() {
        return [this](const lwf::process::Command& command, const std::string& stdin_data, int) {
            lwf::process::RunResult result;
            result.launched = true;
            result.exit_code = 0;
            bool is_target_list = false;
            for (const std::string& arg : command.args) {
                is_target_list |= arg == "--list-types";
            }
            if (is_target_list) {
                result.exit_code = 1;
                result.output = "Error: no selection";
            } else if (command.executable == "wl-paste") {
                result.output = "";
            } else {
                last_copy = stdin_data;
            }
            return result;
        };
    }
    lwf::process::Runner notifier_runner() {
        return [this](const lwf::process::Command& command, const std::string&, int) {
            std::lock_guard<std::mutex> lock(mutex);
            notifier_calls.push_back(command);
            lwf::process::RunResult result;
            result.launched = true;
            result.exit_code = 0;
            return result;
        };
    }
    std::string last_copy;
};

bool HasToast(const Harness& harness, const std::string& body) {
    std::lock_guard<std::mutex> lock(harness.mutex);
    for (const lwf::process::Command& call : harness.notifier_calls) {
        if (std::find(call.args.begin(), call.args.end(), body) != call.args.end()) {
            return true;
        }
    }
    return false;
}

#define SKIP_WITHOUT_SESSION_BUS()                                                          \
    if (std::getenv("DBUS_SESSION_BUS_ADDRESS") == nullptr) {                               \
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)"); \
        return;                                                                              \
    }

}  // namespace

TEST_CASE("portal live: the injector pastes through a stand-in portal and reuses the started session") {
    SKIP_WITHOUT_SESSION_BUS()
    StandInLog log;
    StandInPortal portal(log);
    if (!portal.Start()) {
        MESSAGE("skipped: org.freedesktop.portal.Desktop is owned by another connection on this bus");
        return;
    }
    Harness harness;
    LinuxNotifier notifier(harness.notifier_runner());
    LinuxTextInjector injector;
    injector.SetRunner(harness.clipboard_runner());
    injector.SetNotifier(&notifier);
    injector.SetWaylandPasteBackend(Backend::Portal);
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");

    injector.InjectText("hello portal");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    CHECK(harness.last_copy == "hello portal");  // the clipboard path ran first, unchanged
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.create_sessions == 1);
        CHECK(log.select_devices == 1);
        CHECK(log.starts == 1);
        CHECK(log.types == std::vector<std::uint32_t>{1});
        CHECK(log.parent_windows == std::vector<std::string>{""});
        REQUIRE(log.keys.size() == 4);
    }
    const std::vector<lwf::waylandpaste::ChordKey>& chord = lwf::waylandpaste::PasteChord();
    for (std::size_t i = 0; i < 4; ++i) {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.keys[i].first == chord[i].keysym);
        CHECK(log.keys[i].second == chord[i].state);
    }
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    CHECK_FALSE(HasToast(harness, "Press Ctrl+V to paste"));

    // The second dictation reuses the session: no new CreateSession/Start,
    // four more key events on the same session.
    injector.InjectText("again");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.create_sessions == 1);
        CHECK(log.starts == 1);
        CHECK(log.keys.size() == 8);
    }

    portal.Stop();
}

TEST_CASE("portal live: a Closed announcement retires the kept session and the next paste creates a new one") {
    SKIP_WITHOUT_SESSION_BUS()
    StandInLog log;
    StandInPortal portal(log);
    if (!portal.Start()) {
        MESSAGE("skipped: org.freedesktop.portal.Desktop is owned by another connection on this bus");
        return;
    }
    PortalPaste::Timeouts timeouts;
    timeouts.call_ms = 2000;
    timeouts.request_ms = 2000;
    timeouts.dialog_ms = 2000;
    PortalPaste paste(lwf::waylandpaste::MakeSessionBusTransport(), timeouts);
    REQUIRE(paste.PasteChord());
    CHECK(paste.SessionReady());
    CHECK_FALSE(paste.SessionClosed());

    REQUIRE(portal.EmitClosed());
    // Closed is a broadcast the driver applies on its dispatch thread: wait
    // for that (bounded) instead of racing it with the next paste.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!paste.SessionClosed() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(paste.SessionClosed());

    CHECK(paste.PasteChord());
    CHECK(paste.LastFailure() == PortalFailure::None);
    CHECK_FALSE(paste.SessionClosed());
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.create_sessions == 2);
        CHECK(log.starts == 2);
        CHECK(log.keys.size() == 8);
    }
    portal.Stop();
}

TEST_CASE("portal live: a denied dialog is the manual outcome with the toast, and the next dictation asks again") {
    SKIP_WITHOUT_SESSION_BUS()
    StandInLog log;
    StandInPortal portal(log);
    if (!portal.Start()) {
        MESSAGE("skipped: org.freedesktop.portal.Desktop is owned by another connection on this bus");
        return;
    }
    portal.SetStartCode(1);  // the user cancelled
    Harness harness;
    LinuxNotifier notifier(harness.notifier_runner());
    LinuxTextInjector injector;
    injector.SetRunner(harness.clipboard_runner());
    injector.SetNotifier(&notifier);
    injector.SetWaylandPasteBackend(Backend::Portal);
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");

    injector.InjectText("denied");
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
    CHECK(harness.last_copy == "denied");  // the dictation stays on the clipboard
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    CHECK(HasToast(harness, "Press Ctrl+V to paste"));
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.create_sessions == 1);
        CHECK(log.starts == 1);
        CHECK(log.keys.empty());
    }
    // Approval on the next dictation pastes, through a fresh session.
    portal.SetStartCode(0);
    injector.InjectText("approved");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.create_sessions == 2);
        CHECK(log.keys.size() == 4);
    }
    portal.Stop();
}

TEST_CASE("portal live: a portal whose introspection lacks RemoteDesktop is absent, and no request is made") {
    SKIP_WITHOUT_SESSION_BUS()
    StandInLog log;
    StandInPortal portal(log);
    if (!portal.Start(/*offer_remote_desktop=*/false)) {
        MESSAGE("skipped: org.freedesktop.portal.Desktop is owned by another connection on this bus");
        return;
    }
    Harness harness;
    LinuxNotifier notifier(harness.notifier_runner());
    LinuxTextInjector injector;
    injector.SetRunner(harness.clipboard_runner());
    injector.SetNotifier(&notifier);
    injector.SetWaylandPasteBackend(Backend::Portal);
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");

    injector.InjectText("absent");
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    CHECK(HasToast(harness, "Press Ctrl+V to paste"));
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.create_sessions == 0);
        CHECK(log.keys.empty());
    }
    CHECK_FALSE(lwf::waylandpaste::RemoteDesktopPortalAvailable());
    portal.Stop();
}

TEST_CASE("portal live: the chord waits for a Start response that arrives after the reply") {
    SKIP_WITHOUT_SESSION_BUS()
    StandInLog log;
    StandInPortal portal(log);
    if (!portal.Start()) {
        MESSAGE("skipped: org.freedesktop.portal.Desktop is owned by another connection on this bus");
        return;
    }
    // Start's Response comes 150 ms later from another thread of the
    // stand-in, while the driver is blocked waiting for it.
    portal.DelayStartResponse(150);
    Harness harness;
    LinuxNotifier notifier(harness.notifier_runner());
    LinuxTextInjector injector;
    injector.SetRunner(harness.clipboard_runner());
    injector.SetNotifier(&notifier);
    injector.SetWaylandPasteBackend(Backend::Portal);
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");

    injector.InjectText("slow dialog");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.keys.size() == 4);
    }
    portal.Stop();
}

TEST_CASE("portal live: a Start that never answers times out, closes the request and is the manual outcome") {
    SKIP_WITHOUT_SESSION_BUS()
    StandInLog log;
    StandInPortal portal(log);
    if (!portal.Start()) {
        MESSAGE("skipped: org.freedesktop.portal.Desktop is owned by another connection on this bus");
        return;
    }
    portal.SilenceStart();
    // The driver is driven directly so the wait is short; the injector's
    // production driver waits a minute for a dialog.
    PortalPaste::Timeouts timeouts;
    timeouts.call_ms = 1000;
    timeouts.request_ms = 2000;
    timeouts.dialog_ms = 300;
    PortalPaste paste(lwf::waylandpaste::MakeSessionBusTransport(), timeouts);
    CHECK_FALSE(paste.PasteChord());
    CHECK(paste.LastFailure() == PortalFailure::Timeout);
    CHECK_FALSE(paste.SessionReady());
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.create_sessions == 1);
        CHECK(log.starts == 1);
        CHECK(log.keys.empty());
    }
    // A later approval pastes through a new session.
    portal.AnswerStart();
    CHECK(paste.PasteChord());
    CHECK(paste.LastFailure() == PortalFailure::None);
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.create_sessions == 2);
        CHECK(log.keys.size() == 4);
    }
    portal.Stop();
}

TEST_CASE("portal live: Start granting no keyboard is the manual outcome and no key is sent") {
    SKIP_WITHOUT_SESSION_BUS()
    StandInLog log;
    StandInPortal portal(log);
    if (!portal.Start()) {
        MESSAGE("skipped: org.freedesktop.portal.Desktop is owned by another connection on this bus");
        return;
    }
    portal.SetGrantedDevices(2);  // pointer only
    Harness harness;
    LinuxNotifier notifier(harness.notifier_runner());
    LinuxTextInjector injector;
    injector.SetRunner(harness.clipboard_runner());
    injector.SetNotifier(&notifier);
    injector.SetWaylandPasteBackend(Backend::Portal);
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");

    injector.InjectText("no keyboard");
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    CHECK(HasToast(harness, "Press Ctrl+V to paste"));
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        CHECK(log.starts == 1);
        CHECK(log.keys.empty());
    }
    portal.Stop();
}
