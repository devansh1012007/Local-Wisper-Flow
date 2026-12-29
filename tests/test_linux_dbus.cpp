#include <doctest/doctest.h>

#include "core/Log.h"
#include "os/LinuxDbus.h"
#include "test_env.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using lwf::dbus::DbusArgReader;
using lwf::dbus::DbusArgWriter;
using lwf::dbus::DbusCallResult;
using lwf::dbus::DbusInterface;
using lwf::dbus::DbusMethodResult;
using lwf::dbus::SessionBus;

namespace {

// Scoped environment override (set in the constructor, restored in the
// destructor), following tests/test_singleinstance.cpp.
class EnvOverride {
public:
    EnvOverride(const std::string& name, const std::string& value) : name_(name) {
        const char* old = std::getenv(name.c_str());
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::SetEnv(name.c_str(), value.c_str());
    }
    ~EnvOverride() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }
    EnvOverride(const EnvOverride&) = delete;
    EnvOverride& operator=(const EnvOverride&) = delete;

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

// A bound (not listening) unix socket file named "bus" in `dir`: it has the
// socket file type ResolveSessionBusAddress looks for, without a daemon.
class FakeBusSocket {
public:
    explicit FakeBusSocket(const std::filesystem::path& dir) {
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un address {};
        address.sun_family = AF_UNIX;
        const std::string path = (dir / "bus").string();
        std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
        bound_ = fd_ >= 0
                 && ::bind(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    }
    ~FakeBusSocket() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    FakeBusSocket(const FakeBusSocket&) = delete;
    FakeBusSocket& operator=(const FakeBusSocket&) = delete;
    bool bound() const { return bound_; }

private:
    int fd_ = -1;
    bool bound_ = false;
};

// A listening unix socket named "bus" in `dir` with nothing behind it: the
// connect() handshake completes through the kernel backlog, so a client gets
// a connection that never answers - the shape of a hung session bus.
class SilentBusSocket {
public:
    explicit SilentBusSocket(const std::filesystem::path& dir) {
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un address {};
        address.sun_family = AF_UNIX;
        const std::string path = (dir / "bus").string();
        std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
        listening_ = fd_ >= 0 &&
                     ::bind(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
                     ::listen(fd_, 5) == 0;
    }
    ~SilentBusSocket() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    SilentBusSocket(const SilentBusSocket&) = delete;
    SilentBusSocket& operator=(const SilentBusSocket&) = delete;
    bool listening() const { return listening_; }

private:
    int fd_ = -1;
    bool listening_ = false;
};

// A raw libdbus method-call message: the independent ground truth the
// writer and the reader are checked against.
class RawCall {
public:
    RawCall()
        : message_(dbus_message_new_method_call("org.example.Test", "/org/example/Test",
                                                "org.example.Test", "Ping")) {}
    ~RawCall() {
        if (message_ != nullptr) {
            dbus_message_unref(message_);
        }
    }
    RawCall(const RawCall&) = delete;
    RawCall& operator=(const RawCall&) = delete;
    DBusMessage* get() const { return message_; }

private:
    DBusMessage* message_ = nullptr;
};

std::string OfLength(std::size_t length, char c) {
    return std::string(length, c);
}

// Braced initializer lists cannot appear inside a doctest assertion (the
// preprocessor splits them at the comma), so vectors are built through these.
std::vector<std::string> Strings(std::initializer_list<std::string> items) {
    return std::vector<std::string>(items);
}

std::vector<std::int32_t> Ints(std::initializer_list<std::int32_t> items) {
    return std::vector<std::int32_t>(items);
}

// The specification's bus-name rules, one entry per rule.
const struct { const char* name; bool valid; } kBusNames[] = {
    {"", false},
    {"org", false},                    // one element
    {"org.example", true},
    {"org.example.Ticket-1", true},    // hyphen allowed in bus names
    {"org.7example", false},           // a digit may not start an element
    {"org.example.7", false},
    {"org..example", false},           // empty element
    {".org.example", false},
    {"org.example.", false},
    {":1.47", true},                   // unique names may start elements with digits
    {":org.example", true},
    {":", false},
    {":1", false},                     // still needs two elements
    {":.b", false},
    {"org.example.Hello World", false},
    {"org.example.!", false},
    {"Org.Example", true},
    {"org._ex._", true},
    {"-.b", true},                     // '-' and '_' may start an element
    {"1.2", false},
    {"a-b.c_d", true},
    {"org.ex\xc3\xa4mple", false},     // non-ASCII
};

const struct { const char* name; bool valid; } kInterfaceNames[] = {
    {"", false},
    {"org", false},                    // needs at least two elements
    {"org.example", true},
    {"org.example.Ticket-1", false},   // no hyphen in interface names
    {"org.7example", false},
    {"org.example.7", false},
    {"org..example", false},
    {".org.example", false},
    {"org.example.", false},
    {"Org.Example", true},
    {"org._ex._", true},
    {"a-b.c_d", false},
    {"org.ex\xc3\xa4mple", false},
    {"org.freedesktop.DBus.Properties", true},
};

const struct { const char* path; bool valid; } kObjectPaths[] = {
    {"", false},
    {"/", true},
    {"/foo", true},
    {"/foo/", false},                  // only the root path may end in '/'
    {"//foo", false},
    {"/foo//bar", false},
    {"/foo/bar/", false},
    {"/f\xc3\xb3\xc3\xb3", false},
    {"/foo.bar", false},
    {"/foo-bar", false},
    {"foo", false},
    {"/foo/1", true},
    {"//", false},
    {"/_x", true},
    {"/StatusNotifierItem", true},
};

const struct { const char* name; bool valid; } kMemberNames[] = {
    {"", false},
    {"Ping", true},
    {"7ping", false},                  // may not start with a digit
    {"ping-pong", false},
    {"_", true},
    {"a.b", false},
    {"Ping!", false},
    {"PingPong2", true},
};

// Every misuse below makes libdbus abort the process (SIGABRT) when it reaches
// the library unchecked; the writer must refuse each one and keep running.
const struct { const char* what; std::function<bool(DbusArgWriter&)> misuse; } kWriterMisuse[] = {
    {"invalid UTF-8 string",
     [](DbusArgWriter& w) { return w.WriteString("bad\xc0\x80"); }},
    {"string with an embedded NUL",
     [](DbusArgWriter& w) { return w.WriteString(std::string("a\0b", 3)); }},
    {"invalid object path",
     [](DbusArgWriter& w) { return w.WriteObjectPath("no-leading-slash"); }},
    {"array without an element type",
     [](DbusArgWriter& w) { return w.WriteArray("", [](DbusArgWriter&) {}); }},
    {"array with two element types",
     [](DbusArgWriter& w) { return w.WriteArray("ii", [](DbusArgWriter&) {}); }},
    {"array of two bare types",
     [](DbusArgWriter& w) { return w.WriteArray("sv", [](DbusArgWriter&) {}); }},
    {"variant without a type",
     [](DbusArgWriter& w) { return w.WriteVariant("", [](DbusArgWriter&) {}); }},
    {"variant with two types",
     [](DbusArgWriter& w) { return w.WriteVariant("ii", [](DbusArgWriter&) {}); }},
    {"dict entry outside an array",
     [](DbusArgWriter& w) {
         return w.WriteDictEntry([](DbusArgWriter& e) {
             e.WriteString("k");
             e.WriteString("v");
         });
     }},
    {"array element of the wrong type",
     [](DbusArgWriter& w) {
         return w.WriteArray("s", [](DbusArgWriter& a) { a.WriteInt32(7); });
     }},
    {"struct shorter than its declared signature",
     [](DbusArgWriter& w) {
         return w.WriteArray("(ii)", [](DbusArgWriter& a) {
             a.WriteStruct([](DbusArgWriter& s) { s.WriteInt32(1); });
         });
     }},
    {"struct field of the wrong type",
     [](DbusArgWriter& w) {
         return w.WriteArray("(ii)", [](DbusArgWriter& a) {
             a.WriteStruct([](DbusArgWriter& s) {
                 s.WriteInt32(1);
                 s.WriteString("two");
             });
         });
     }},
    {"declared container signature disagreeing with the enclosing signature",
     [](DbusArgWriter& w) {
         return w.WriteArray("(as)", [](DbusArgWriter& a) {
             a.WriteStruct([](DbusArgWriter& s) {
                 s.WriteArray("i", [](DbusArgWriter& inner) { inner.WriteInt32(1); });
             });
         });
     }},
    {"variant holding two values",
     [](DbusArgWriter& w) {
         return w.WriteVariant("s", [](DbusArgWriter& v) {
             v.WriteString("one");
             v.WriteString("two");
         });
     }},
    {"variant holding nothing",
     [](DbusArgWriter& w) { return w.WriteVariant("s", [](DbusArgWriter&) {}); }},
    {"variant value of the wrong type",
     [](DbusArgWriter& w) {
         return w.WriteVariant("as", [](DbusArgWriter& v) { v.WriteString("x"); });
     }},
    {"dict entry with a non-basic key",
     [](DbusArgWriter& w) {
         return w.WriteArray("{sv}", [](DbusArgWriter& a) {
             a.WriteDictEntry([](DbusArgWriter& e) {
                 e.WriteStruct([](DbusArgWriter& s) { s.WriteInt32(1); });
                 e.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString("v"); });
             });
         });
     }},
    {"dict entry with one field",
     [](DbusArgWriter& w) {
         return w.WriteArray("{sv}", [](DbusArgWriter& a) {
             a.WriteDictEntry([](DbusArgWriter& e) { e.WriteString("k"); });
         });
     }},
    {"struct with no field",
     [](DbusArgWriter& w) { return w.WriteStruct([](DbusArgWriter&) {}); }},
};

// A raw libdbus connection that records the next broadcast signal of the
// test interface - an independent observer for EmitSignal.
class RawSubscriber {
public:
    explicit RawSubscriber(const std::string& address) {
        DBusError error;
        dbus_error_init(&error);
        connection_ = dbus_connection_open_private(address.c_str(), &error);
        dbus_error_free(&error);
        if (connection_ == nullptr) {
            return;
        }
        dbus_connection_set_exit_on_disconnect(connection_, FALSE);
        dbus_error_init(&error);
        const dbus_bool_t registered = dbus_bus_register(connection_, &error);
        dbus_error_free(&error);
        if (!registered) {
            return;
        }
        dbus_error_init(&error);
        dbus_bus_add_match(connection_, "type='signal',interface='org.localwisperflow.Test'", &error);
        dbus_error_free(&error);
        if (!dbus_connection_add_filter(connection_, &RawSubscriber::OnMessage, this, nullptr)) {
            return;
        }
        ready_ = true;
    }
    ~RawSubscriber() {
        if (connection_ != nullptr) {
            if (ready_) {
                dbus_connection_remove_filter(connection_, &RawSubscriber::OnMessage, this);
            }
            dbus_connection_close(connection_);
            dbus_connection_unref(connection_);
        }
    }
    RawSubscriber(const RawSubscriber&) = delete;
    RawSubscriber& operator=(const RawSubscriber&) = delete;

    bool ready() const { return ready_; }

    // Pumps the connection for up to `timeout_ms`, returning once a signal
    // of the test interface arrived.
    bool WaitForSignal(int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!received_ && std::chrono::steady_clock::now() < deadline) {
            dbus_connection_read_write_dispatch(connection_, 20);
        }
        return received_;
    }

    std::string path;
    std::string interface;
    std::string member;
    std::string signature;
    dbus_int32_t number = 0;
    std::string text;

private:
    static DBusHandlerResult OnMessage(DBusConnection*, DBusMessage* message, void* user_data) {
        auto* self = static_cast<RawSubscriber*>(user_data);
        if (!dbus_message_is_signal(message, "org.localwisperflow.Test", "Changed")) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        self->path = dbus_message_get_path(message);
        self->interface = dbus_message_get_interface(message);
        self->member = dbus_message_get_member(message);
        self->signature = dbus_message_get_signature(message);
        DbusArgReader body(message);
        body.ReadInt32(self->number);
        body.ReadString(self->text);
        self->received_ = true;
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    DBusConnection* connection_ = nullptr;
    bool ready_ = false;
    bool received_ = false;
};

DbusMethodResult Echo(DbusArgReader& args, DbusArgWriter& reply) {
    std::string text;
    if (!args.ReadString(text)) {
        return DbusMethodResult::InvalidArgs("Ping takes one string: " + args.Error());
    }
    if (!args.AtEnd()) {
        return DbusMethodResult::InvalidArgs("Ping takes exactly one argument");
    }
    reply.WriteString("echo: " + text);
    return DbusMethodResult::Ok();
}

DbusMethodResult Deny(DbusArgReader&, DbusArgWriter&) {
    return DbusMethodResult::Error("org.localwisperflow.Test.Error.Denied", "denied by test");
}

DbusMethodResult Throw(DbusArgReader&, DbusArgWriter&) {
    throw std::runtime_error("handler failure injected by the test");
}

// Replies a{sv}: {"Status": variant "Active", "Count": variant 3}.
DbusMethodResult Properties(DbusArgReader& args, DbusArgWriter& reply) {
    if (!args.AtEnd()) {
        return DbusMethodResult::InvalidArgs("Properties takes no arguments");
    }
    reply.WriteArray("{sv}", [](DbusArgWriter& entries) {
        entries.WriteDictEntry([](DbusArgWriter& entry) {
            entry.WriteString("Status");
            entry.WriteVariant("s", [](DbusArgWriter& value) { value.WriteString("Active"); });
        });
        entries.WriteDictEntry([](DbusArgWriter& entry) {
            entry.WriteString("Count");
            entry.WriteVariant("i", [](DbusArgWriter& value) { value.WriteInt32(3); });
        });
    });
    return DbusMethodResult::Ok();
}

DbusInterface TestInterface() {
    DbusInterface interface;
    interface.name = "org.localwisperflow.Test";
    interface.methods["Ping"] = Echo;
    interface.methods["Deny"] = Deny;
    interface.methods["Throw"] = Throw;
    interface.methods["Properties"] = Properties;
    return interface;
}

}  // namespace

TEST_CASE("dbus bus names follow the specification's valid-name rules") {
    for (const auto& entry : kBusNames) {
        CAPTURE(std::string(entry.name));
        CHECK(lwf::dbus::IsValidBusName(entry.name) == entry.valid);
    }
    // 255 bytes is the maximum, 256 is one too many ("org." + filler).
    CHECK(lwf::dbus::IsValidBusName("org." + OfLength(251, 'a')));
    CHECK_FALSE(lwf::dbus::IsValidBusName("org." + OfLength(252, 'a')));
}

TEST_CASE("dbus interface names follow the specification's valid-name rules") {
    for (const auto& entry : kInterfaceNames) {
        CAPTURE(std::string(entry.name));
        CHECK(lwf::dbus::IsValidInterfaceName(entry.name) == entry.valid);
    }
    CHECK(lwf::dbus::IsValidInterfaceName("org." + OfLength(251, 'a')));
    CHECK_FALSE(lwf::dbus::IsValidInterfaceName("org." + OfLength(252, 'a')));
}

TEST_CASE("dbus object paths follow the specification's rules") {
    for (const auto& entry : kObjectPaths) {
        CAPTURE(std::string(entry.path));
        CHECK(lwf::dbus::IsValidObjectPath(entry.path) == entry.valid);
    }
    // Object paths have no length limit.
    CHECK(lwf::dbus::IsValidObjectPath("/" + OfLength(1000, 'a')));
}

TEST_CASE("dbus member names follow the specification's rules") {
    for (const auto& entry : kMemberNames) {
        CAPTURE(std::string(entry.name));
        CHECK(lwf::dbus::IsValidMemberName(entry.name) == entry.valid);
    }
    CHECK(lwf::dbus::IsValidMemberName(OfLength(255, 'a')));
    CHECK_FALSE(lwf::dbus::IsValidMemberName(OfLength(256, 'a')));
}

TEST_CASE("dbus naming rules stay within what libdbus accepts") {
    // The daemon validates names with the same library: every name the
    // wrapper accepts must be accepted by libdbus too, or handing it on
    // would trip libdbus's abort. Interfaces, paths and members match
    // libdbus exactly; bus names are checked in the safe direction only.
    for (const auto& entry : kBusNames) {
        CAPTURE(std::string(entry.name));
        if (entry.valid) {
            CHECK(dbus_validate_bus_name(entry.name, nullptr) != FALSE);
        }
    }
    for (const auto& entry : kInterfaceNames) {
        CAPTURE(std::string(entry.name));
        CHECK((dbus_validate_interface(entry.name, nullptr) != FALSE) == entry.valid);
    }
    for (const auto& entry : kObjectPaths) {
        CAPTURE(std::string(entry.path));
        CHECK((dbus_validate_path(entry.path, nullptr) != FALSE) == entry.valid);
    }
    for (const auto& entry : kMemberNames) {
        CAPTURE(std::string(entry.name));
        CHECK((dbus_validate_member(entry.name, nullptr) != FALSE) == entry.valid);
    }
    // libdbus is more lenient than the specification for unique names: it
    // accepts a lone colon and names without two non-empty elements. The
    // wrapper follows the specification and rejects them; being stricter
    // than libdbus is the direction that cannot cause an abort.
    for (const char* lenient : {":", ":1", ":.b"}) {
        CAPTURE(lenient);
        CHECK(dbus_validate_bus_name(lenient, nullptr) != FALSE);
        CHECK_FALSE(lwf::dbus::IsValidBusName(lenient));
    }
}

TEST_CASE("dbus argument writer and reader round-trip basic types") {
    RawCall call;
    REQUIRE(call.get() != nullptr);
    {
        DbusArgWriter writer(call.get());
        REQUIRE(writer.WriteString("hello \xe2\x82\xac"));
        REQUIRE(writer.WriteObjectPath("/a/b"));
        REQUIRE(writer.WriteInt32(-42));
        REQUIRE(writer.WriteUInt32(4000000000u));
        REQUIRE(writer.WriteInt64(-5000000000LL));
        REQUIRE(writer.WriteBoolean(true));
        REQUIRE(writer.WriteBoolean(false));
        REQUIRE(writer.WriteDouble(2.5));
        REQUIRE(writer.WriteByte(200));
        CHECK_FALSE(writer.Failed());
    }
    CHECK(std::string(dbus_message_get_signature(call.get())) == "soiuxbbdy");

    DbusArgReader reader(call.get());
    CHECK(reader.Signature() == "s");  // the current argument, not the whole body
    std::string text;
    std::string path;
    std::int32_t i32 = 0;
    std::uint32_t u32 = 0;
    std::int64_t i64 = 0;
    bool b = false;
    double d = 0;
    std::uint8_t byte = 0;
    REQUIRE(reader.ReadString(text));
    CHECK(text == "hello \xe2\x82\xac");
    REQUIRE(reader.ReadObjectPath(path));
    CHECK(path == "/a/b");
    REQUIRE(reader.ReadInt32(i32));
    CHECK(i32 == -42);
    REQUIRE(reader.ReadUInt32(u32));
    CHECK(u32 == 4000000000u);
    REQUIRE(reader.ReadInt64(i64));
    CHECK(i64 == -5000000000LL);
    REQUIRE(reader.ReadBoolean(b));
    CHECK(b);
    REQUIRE(reader.ReadBoolean(b));
    CHECK_FALSE(b);
    REQUIRE(reader.ReadDouble(d));
    CHECK(d == doctest::Approx(2.5));
    REQUIRE(reader.ReadByte(byte));
    CHECK(byte == 200);
    CHECK(reader.AtEnd());
    CHECK(reader.Signature().empty());
    CHECK_FALSE(reader.Failed());
}

TEST_CASE("dbus argument writer and reader round-trip containers") {
    RawCall call;
    REQUIRE(call.get() != nullptr);
    {
        DbusArgWriter writer(call.get());
        REQUIRE(writer.WriteStringArray({"a", "b"}));
        REQUIRE(writer.WriteStruct([](DbusArgWriter& s) {
            s.WriteInt32(7);
            s.WriteString("seven");
        }));
        REQUIRE(writer.WriteVariant("s", [](DbusArgWriter& v) { v.WriteString("plain"); }));
        REQUIRE(writer.WriteVariant("as", [](DbusArgWriter& v) { v.WriteStringArray({"x", "y"}); }));
        REQUIRE(writer.WriteArray("(ii)", [](DbusArgWriter& a) {
            a.WriteStruct([](DbusArgWriter& s) {
                s.WriteInt32(1);
                s.WriteInt32(2);
            });
            a.WriteStruct([](DbusArgWriter& s) {
                s.WriteInt32(3);
                s.WriteInt32(4);
            });
        }));
        REQUIRE(writer.WriteArray("{sv}", [](DbusArgWriter& entries) {
            entries.WriteDictEntry([](DbusArgWriter& entry) {
                entry.WriteString("k1");
                entry.WriteVariant("i", [](DbusArgWriter& value) { value.WriteInt32(5); });
            });
            entries.WriteDictEntry([](DbusArgWriter& entry) {
                entry.WriteString("k2");
                entry.WriteVariant("s", [](DbusArgWriter& value) { value.WriteString("z"); });
            });
        }));
        REQUIRE(writer.WriteStringArray({}));  // an empty array is valid
        CHECK_FALSE(writer.Failed());
    }
    // A variant's signature is just "v": what it holds travels inside it.
    CHECK(std::string(dbus_message_get_signature(call.get())) == "as(is)vva(ii)a{sv}as");

    DbusArgReader reader(call.get());
    CHECK(reader.Signature() == "as");
    std::vector<std::string> strings;
    REQUIRE(reader.ReadStringArray(strings));
    CHECK(strings == Strings({"a", "b"}));

    std::int32_t seven = 0;
    std::string name;
    REQUIRE(reader.ReadStruct([&](DbusArgReader& s) {
        s.ReadInt32(seven);
        s.ReadString(name);
    }));
    CHECK(seven == 7);
    CHECK(name == "seven");

    std::string plain;
    REQUIRE(reader.ReadVariant([&](DbusArgReader& v) {
        CHECK(v.ArgType() == DBUS_TYPE_STRING);
        v.ReadString(plain);
        CHECK(v.AtEnd());
    }));
    CHECK(plain == "plain");

    std::vector<std::string> nested;
    REQUIRE(reader.ReadVariant([&](DbusArgReader& v) { v.ReadStringArray(nested); }));
    CHECK(nested == Strings({"x", "y"}));

    std::vector<std::int32_t> flat;
    REQUIRE(reader.ReadArray([&](DbusArgReader& a) {
        while (!a.AtEnd()) {
            a.ReadStruct([&](DbusArgReader& s) {
                std::int32_t first = 0;
                std::int32_t second = 0;
                s.ReadInt32(first);
                s.ReadInt32(second);
                flat.push_back(first);
                flat.push_back(second);
            });
        }
    }));
    CHECK(flat == Ints({1, 2, 3, 4}));

    std::vector<std::pair<std::string, std::string>> entries;
    REQUIRE(reader.ReadArray([&](DbusArgReader& a) {
        while (!a.AtEnd()) {
            a.ReadDictEntry([&](DbusArgReader& entry) {
                std::string key;
                std::string value;
                entry.ReadString(key);
                entry.ReadVariant([&](DbusArgReader& v) {
                    if (v.ArgType() == DBUS_TYPE_STRING) {
                        v.ReadString(value);
                    } else {
                        std::int32_t number = 0;
                        v.ReadInt32(number);
                        value = std::to_string(number);
                    }
                });
                entries.emplace_back(key, value);
            });
        }
    }));
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].first == "k1");
    CHECK(entries[0].second == "5");
    CHECK(entries[1].first == "k2");
    CHECK(entries[1].second == "z");

    std::vector<std::string> empty;
    REQUIRE(reader.ReadStringArray(empty));
    CHECK(empty.empty());
    CHECK(reader.AtEnd());
    CHECK_FALSE(reader.Failed());
}

TEST_CASE("dbus argument writer refuses misuse that would abort libdbus") {
    for (const auto& entry : kWriterMisuse) {
        CAPTURE(entry.what);
        RawCall call;
        REQUIRE(call.get() != nullptr);
        DbusArgWriter writer(call.get());
        // The process surviving this line is the point: libdbus aborts on
        // each of these when they reach it unchecked.
        CHECK_FALSE(entry.misuse(writer));
        CHECK(writer.Failed());
        CHECK_FALSE(writer.Error().empty());
        // The failure is sticky: nothing further reaches libdbus.
        CHECK_FALSE(writer.WriteInt32(1));
    }
    // An exception from a callback abandons the open container before it
    // escapes, so the caller still owns a well-formed iterator.
    RawCall call;
    REQUIRE(call.get() != nullptr);
    DbusArgWriter writer(call.get());
    CHECK_THROWS_AS(writer.WriteStruct([](DbusArgWriter&) { throw std::runtime_error("boom"); }),
                   std::runtime_error);
}

TEST_CASE("dbus argument reader reports mismatches instead of returning garbage") {
    SUBCASE("a wrong type is refused and the failure is sticky") {
        RawCall call;
        DbusArgWriter writer(call.get());
        REQUIRE(writer.WriteInt32(7));
        DbusArgReader reader(call.get());
        std::string text = "untouched";
        CHECK_FALSE(reader.ReadString(text));
        CHECK(text == "untouched");
        CHECK(reader.Error().find("expected 's'") != std::string::npos);
        CHECK(reader.Error().find("got 'i'") != std::string::npos);
        CHECK(reader.Failed());
        std::int32_t number = 0;
        CHECK_FALSE(reader.ReadInt32(number));  // sticky, even for the right type
    }
    SUBCASE("a read past the end is refused") {
        RawCall call;
        DbusArgReader reader(call.get());
        CHECK(reader.AtEnd());
        CHECK(reader.Signature().empty());
        std::int32_t number = 0;
        CHECK_FALSE(reader.ReadInt32(number));
        CHECK(reader.Error().find("ends here") != std::string::npos);
        CHECK_FALSE(reader.Skip());
        // A reader without a message is an empty body, never a libdbus call.
        DbusArgReader messageless(nullptr);
        CHECK(messageless.AtEnd());
        CHECK_FALSE(messageless.ReadInt32(number));
    }
    SUBCASE("a container read on a basic value is refused") {
        RawCall call;
        DbusArgWriter writer(call.get());
        REQUIRE(writer.WriteInt32(7));
        DbusArgReader reader(call.get());
        CHECK_FALSE(reader.ReadStruct([](DbusArgReader&) {}));
        CHECK_FALSE(reader.ReadVariant([](DbusArgReader&) {}));
        std::vector<std::string> strings;
        CHECK_FALSE(reader.ReadStringArray(strings));
    }
    SUBCASE("a nested failure marks the whole read") {
        RawCall call;
        DbusArgWriter writer(call.get());
        REQUIRE(writer.WriteStruct([](DbusArgWriter& s) { s.WriteInt32(1); }));
        DbusArgReader reader(call.get());
        CHECK_FALSE(reader.ReadStruct([](DbusArgReader& s) {
            std::string text;
            s.ReadString(text);
        }));
        CHECK(reader.Failed());
    }
    SUBCASE("skip moves past an argument of any type") {
        RawCall call;
        DbusArgWriter writer(call.get());
        REQUIRE(writer.WriteStringArray({"a"}));
        REQUIRE(writer.WriteInt32(9));
        DbusArgReader reader(call.get());
        REQUIRE(reader.Skip());
        CHECK(reader.Signature() == "i");
        std::int32_t number = 0;
        REQUIRE(reader.ReadInt32(number));
        CHECK(number == 9);
    }
}

TEST_CASE("dbus argument reader refuses a string past a byte bound before copying it") {
    RawCall call;
    DbusArgWriter writer(call.get());
    REQUIRE(writer.WriteString(OfLength(100, 'a')));
    REQUIRE(writer.WriteString(OfLength(101, 'b')));
    DbusArgReader reader(call.get());
    std::string value;
    // Exactly the bound is read; the unbounded read still copies anything.
    REQUIRE(reader.ReadString(value, 100));
    CHECK(value == OfLength(100, 'a'));
    // One byte past the bound fails and leaves the destination untouched.
    value = "untouched";
    CHECK_FALSE(reader.ReadString(value, 100));
    CHECK(value == "untouched");
    CHECK(reader.Failed());
    CHECK(reader.Error().find("longer than 100 bytes") != std::string::npos);
}

TEST_CASE("dbus log text cannot carry a forged log line") {
    using lwf::dbus::SanitizeBusText;
    // A watcher's error message with newlines, a tab, a carriage return and an
    // escape sequence: every control character becomes visible, nothing can
    // start a new log line.
    const std::string forged = "boom\n[2026-12-29 10:00:00] [INFO] tray: StatusNotifierItem "
                               "registered\r\n\t[WARN] dbus: forged\x1b[31mred\x7f";
    const std::string safe = SanitizeBusText(forged);
    for (char control : std::string("\n\r\t\x1b\x7f")) {
        CHECK(safe.find(control) == std::string::npos);
    }
    CHECK(safe.find("\\n[2026-12-29 10:00:00] [INFO] tray: StatusNotifierItem registered") !=
          std::string::npos);
    CHECK(safe.find("\\r\\n\\t[WARN] dbus: forged") != std::string::npos);
    CHECK(safe.find("\\u001b[31mred\\u007f") != std::string::npos);
    // The text itself is kept, in order, on the one line.
    CHECK(safe.find("boom") == 0);
    CHECK(std::count(safe.begin(), safe.end(), '\n') == 0);

    // Ordinary text - an error name and message - passes through unchanged.
    const std::string plain = "org.freedesktop.DBus.Error.ServiceUnknown: The name "
                              "org.kde.StatusNotifierWatcher was not provided by any .service files";
    CHECK(SanitizeBusText(plain) == plain);
    CHECK(SanitizeBusText("").empty());
    // UTF-8 is not touched, and the C1 controls (valid UTF-8 that still steer
    // a terminal) are escaped like the C0 ones.
    CHECK(SanitizeBusText("caf\xc3\xa9 \xe2\x80\x94 na\xc3\xafve") == "caf\xc3\xa9 \xe2\x80\x94 na\xc3\xafve");
    CHECK(SanitizeBusText("a\xc2\x9b" "b") == "a\\u009bb");

    // Length cap: cut text ends in "..." and never splits a UTF-8 sequence.
    const std::string long_text(1000, 'a');
    const std::string cut = SanitizeBusText(long_text, 50);
    CHECK(cut.size() == 53);
    CHECK(cut == std::string(50, 'a') + "...");
    std::string accented;
    for (int i = 0; i < 40; ++i) {
        accented += "\xc3\xa9";
    }
    const std::string cut_accented = SanitizeBusText(accented, 51);
    CHECK(cut_accented.size() == 53);  // 25 whole characters (50 bytes) plus "..."
    CHECK(cut_accented.substr(0, 50) == accented.substr(0, 50));
    CHECK(cut_accented.substr(50) == "...");
    // Text within the cap is not touched at all.
    CHECK(SanitizeBusText(plain, 256) == plain);
    CHECK(SanitizeBusText("abc", 3) == "abc");
}

TEST_CASE("dbus connect gives up on a bus that accepts and never answers") {
    // libdbus's own registration (dbus_bus_register) waited 69 s against this
    // shape of bus on the daemon's main thread; the wrapper bounds the Hello
    // round trip itself.
    const std::filesystem::path base =
        std::filesystem::temp_directory_path() / ("lwf-dbus-silent-" + lwf_test::PidToken());
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    REQUIRE(std::filesystem::create_directories(base, ec));
    {
        SilentBusSocket socket(base);
        REQUIRE(socket.listening());
        EnvOverride session("DBUS_SESSION_BUS_ADDRESS",
                            "unix:path=" + (base / "bus").string());
        EnvOverride runtime("XDG_RUNTIME_DIR", "");
        SessionBus bus;
        const std::size_t before = lwf::Log::RecentLines(1000).size();
        const auto started = std::chrono::steady_clock::now();
        CHECK_FALSE(bus.Connect(300));
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();
        CHECK(elapsed >= 250);   // it did wait for the timeout it was given
        CHECK(elapsed < 3000);   // and it did not wait for libdbus's own bound
        CHECK_FALSE(bus.IsConnected());
        // The failure is reported once, at Warning, naming the cause.
        std::vector<std::string> lines = lwf::Log::RecentLines(1000);
        REQUIRE(lines.size() == before + 1);
        CHECK(lines.back().find("[WARN] dbus: calling Hello on org.freedesktop.DBus failed: "
                                "org.freedesktop.DBus.Error.NoReply") != std::string::npos);
        // The failed attempt is torn down: the next one is a fresh attempt,
        // not a reuse of the half-open connection.
        CHECK_FALSE(bus.Connect(300));
        CHECK_FALSE(bus.IsConnected());
        bus.Shutdown();  // idempotent on a connection that never registered
    }
    std::filesystem::remove_all(base, ec);
}

TEST_CASE("dbus match rule is built from validated names only") {
    using lwf::dbus::BuildMatchRule;
    CHECK(BuildMatchRule("org.freedesktop.DBus", "NameOwnerChanged", "org.kde.StatusNotifierWatcher",
                         "org.freedesktop.DBus") ==
          "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
          "member='NameOwnerChanged',arg0='org.kde.StatusNotifierWatcher'");
    CHECK(BuildMatchRule("org.kde.StatusNotifierWatcher", "StatusNotifierHostRegistered",
                         std::string(), "org.kde.StatusNotifierWatcher") ==
          "type='signal',sender='org.kde.StatusNotifierWatcher',"
          "interface='org.kde.StatusNotifierWatcher',member='StatusNotifierHostRegistered'");
    // No sender asked for: the rule has no sender term (any connection's).
    CHECK(BuildMatchRule("org.freedesktop.DBus", "NameOwnerChanged", "org.kde.StatusNotifierWatcher") ==
          "type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged',"
          "arg0='org.kde.StatusNotifierWatcher'");
    CHECK(BuildMatchRule("org.kde.StatusNotifierWatcher", "StatusNotifierHostRegistered") ==
          "type='signal',interface='org.kde.StatusNotifierWatcher',"
          "member='StatusNotifierHostRegistered'");
    // A name the specification does not allow yields no rule at all: the
    // rule string is sent to the bus verbatim, so nothing unvalidated may
    // reach it (a quote in a value would end the quoted term early).
    CHECK(BuildMatchRule("org.freedesktop.DBus", "NameOwnerChanged", "org.kde.Status'").empty());
    CHECK(BuildMatchRule("org.freedesktop.DBus", "NameOwnerChanged", "no-dots").empty());
    CHECK(BuildMatchRule("org.freedesktop.DBus", "bad member", "").empty());
    CHECK(BuildMatchRule("", "Member", "").empty());
    CHECK(BuildMatchRule("org.example", "7member", "").empty());
    // The sender is validated the same way.
    CHECK(BuildMatchRule("org.example", "Member", "", "org.freedesktop.DBus'").empty());
    CHECK(BuildMatchRule("org.example", "Member", "", "no-dots").empty());
    CHECK(BuildMatchRule("org.example", "Member", "", "org.freedesktop.DBus") ==
          "type='signal',sender='org.freedesktop.DBus',interface='org.example',member='Member'");
    CHECK(BuildMatchRule("org.example", "Member", "", ":1.47") ==
          "type='signal',sender=':1.47',interface='org.example',member='Member'");
}

TEST_CASE("dbus a subscription's sender is checked against the delivered message's sender") {
    using lwf::dbus::SignalSenderMatches;
    // No sender asked for: any sender is accepted, as before the check existed.
    CHECK(SignalSenderMatches("", ":1.5", ""));
    CHECK(SignalSenderMatches("", "", ""));
    // A unique name is compared as it is: the bus writes the sender's unique
    // name into every message it delivers.
    CHECK(SignalSenderMatches(":1.5", ":1.5", ""));
    CHECK_FALSE(SignalSenderMatches(":1.5", ":1.6", ""));
    CHECK_FALSE(SignalSenderMatches(":1.5", "", ""));  // nothing to verify against
    // org.freedesktop.DBus is the bus daemon's unique name as well as its
    // well-known one, so the signals the bus itself sends carry it verbatim.
    CHECK(SignalSenderMatches("org.freedesktop.DBus", "org.freedesktop.DBus", ""));
    CHECK_FALSE(SignalSenderMatches("org.freedesktop.DBus", ":1.5", ""));
    CHECK_FALSE(SignalSenderMatches("org.freedesktop.DBus", "org.freedesktop.DBus.Fake", ""));
    // Any other well-known name never appears as a sender: the message carries
    // the unique name of the connection that owns it.
    CHECK(SignalSenderMatches("org.kde.StatusNotifierWatcher", ":1.5", ":1.5"));
    CHECK_FALSE(SignalSenderMatches("org.kde.StatusNotifierWatcher", ":1.6", ":1.5"));
    CHECK_FALSE(SignalSenderMatches("org.kde.StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
                                    ":1.5"));
    // An owner that is not known accepts nothing.
    CHECK_FALSE(SignalSenderMatches("org.kde.StatusNotifierWatcher", ":1.5", ""));
}

TEST_CASE("dbus live: a subscription with a sender hears its owner only and follows a new owner") {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr || *address == '\0') {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    const std::string interface = "org.localwisperflow.Test";
    const std::string source = "org.localwisperflow.Source" + lwf_test::PidToken();

    SessionBus subscriber;
    REQUIRE(subscriber.Connect());
    std::atomic<int> pings{0};
    const auto on_ping = [&pings](DbusArgReader&) { ++pings; };
    // An invalid sender is refused before anything reaches the bus.
    CHECK_FALSE(subscriber.AddMatch(interface, "Ping", on_ping, "", "not a name"));
    REQUIRE(subscriber.AddMatch(interface, "Ping", on_ping, "", source));
    auto wait_for = [](const std::atomic<int>& counter, int expected) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (counter.load() < expected && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return counter.load() >= expected;
    };

    SessionBus first;
    REQUIRE(first.Connect());
    REQUIRE(first.RequestName(source));
    REQUIRE(first.EmitSignal("/lwf/Test", interface, "Ping"));
    CHECK(wait_for(pings, 1));
    // Another connection's signal with the same interface and member is not
    // the subscribed sender's: the handler does not run.
    SessionBus other;
    REQUIRE(other.Connect());
    REQUIRE(other.EmitSignal("/lwf/Test", interface, "Ping"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(pings.load() == 1);

    // The name changes owner: the rule follows it, and so does the check.
    first.Shutdown();
    SessionBus second;
    REQUIRE(second.Connect());
    REQUIRE(second.RequestName(source));
    REQUIRE(second.EmitSignal("/lwf/Test", interface, "Ping"));
    CHECK(wait_for(pings, 2));
    REQUIRE(other.EmitSignal("/lwf/Test", interface, "Ping"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(pings.load() == 2);

    // Once the name has no owner at all, nobody's signal is the sender's.
    second.Shutdown();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    REQUIRE(other.EmitSignal("/lwf/Test", interface, "Ping"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(pings.load() == 2);

    // The bus's own signals are matched by their literal sender: the owner
    // change of the source name, as org.freedesktop.DBus announces it.
    std::atomic<int> owners{0};
    REQUIRE(subscriber.AddMatch("org.freedesktop.DBus", "NameOwnerChanged",
                                [&owners](DbusArgReader&) { ++owners; }, source,
                                "org.freedesktop.DBus"));
    SessionBus third;
    REQUIRE(third.Connect());
    REQUIRE(third.RequestName(source));
    CHECK(wait_for(owners, 1));
    REQUIRE(third.EmitSignal("/lwf/Test", interface, "Ping"));
    CHECK(wait_for(pings, 3));
    subscriber.Shutdown();
    other.Shutdown();
    third.Shutdown();
}

TEST_CASE("dbus live: a subscribed signal reaches its handler, filtered by arg0") {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr || *address == '\0') {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    const std::string interface = "org.localwisperflow.Test";
    const std::string emitter_name = "org.localwisperflow.Emitter" + lwf_test::PidToken();

    SessionBus subscriber;
    REQUIRE(subscriber.Connect());
    std::atomic<int> pings{0};
    std::atomic<int> named{0};
    std::string seen;
    std::mutex seen_mutex;
    // Plain signal: no body.
    REQUIRE(subscriber.AddMatch(interface, "Ping",
                                [&pings](DbusArgReader&) { ++pings; }));
    // Signal with a first string argument, filtered on it.
    REQUIRE(subscriber.AddMatch(interface, "Named",
                                [&named, &seen, &seen_mutex](DbusArgReader& args) {
                                    ++named;
                                    std::string value;
                                    if (args.ReadString(value)) {
                                        std::lock_guard<std::mutex> lock(seen_mutex);
                                        seen = value;
                                    }
                                },
                                "org.example.Wanted"));
    CHECK_FALSE(subscriber.AddMatch("bad interface", "Ping", [](DbusArgReader&) {}));
    CHECK_FALSE(subscriber.AddMatch(interface, "Ping", [](DbusArgReader&) {}, "not a name"));
    CHECK_FALSE(subscriber.AddMatch(interface, "Ping", nullptr));
    // A second, empty handler for the same rule: every subscriber runs.
    std::atomic<int> second{0};
    REQUIRE(subscriber.AddMatch(interface, "Ping", [&second](DbusArgReader&) { ++second; }));

    SessionBus emitter;
    REQUIRE(emitter.Connect());
    auto wait_for = [](const std::atomic<int>& counter, int expected) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (counter.load() < expected && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return counter.load() >= expected;
    };
    REQUIRE(emitter.EmitSignal("/lwf/Test", interface, "Ping"));
    CHECK(wait_for(pings, 1));
    CHECK(wait_for(second, 1));
    const auto signal_named = [&](const std::string& value) {
        return emitter.EmitSignal("/lwf/Test", interface, "Named",
                                  [&value](DbusArgWriter& body) { body.WriteString(value); });
    };
    REQUIRE(signal_named("org.example.Wanted"));
    CHECK(wait_for(named, 1));
    {
        std::lock_guard<std::mutex> lock(seen_mutex);
        CHECK(seen == "org.example.Wanted");
    }
    // A different first argument never reaches the handler (the bus drops it
    // before the connection sees it); a method call is not a signal either.
    REQUIRE(signal_named("org.example.Other"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(named.load() == 1);
    // Signals from another interface or member are not delivered.
    REQUIRE(emitter.EmitSignal("/lwf/Test", "org.localwisperflow.Other", "Ping"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(pings.load() == 1);
    // Shutdown ends the subscriptions; a late signal is not delivered.
    subscriber.Shutdown();
    REQUIRE(emitter.EmitSignal("/lwf/Test", interface, "Ping"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(pings.load() == 1);
    emitter.Shutdown();
}

TEST_CASE("dbus live: a peer's error message with newlines stays on one log line") {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr || *address == '\0') {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    const std::string name = "org.localwisperflow.Forge" + lwf_test::PidToken();
    SessionBus peer;
    REQUIRE(peer.Connect());
    REQUIRE(peer.RequestName(name));
    DbusInterface forging;
    forging.name = "org.localwisperflow.Test";
    forging.methods["Boom"] = [](DbusArgReader&, DbusArgWriter&) {
        return DbusMethodResult::Error("org.localwisperflow.Test.Boom",
                                       "boom\n[2026-12-29 10:00:00] [INFO] tray: forged");
    };
    REQUIRE(peer.ExportObject("/lwf/Forge", {forging}));

    SessionBus caller;
    REQUIRE(caller.Connect());
    const std::size_t before = lwf::Log::RecentLines(1000).size();
    const DbusCallResult result = caller.CallMethod(name, "/lwf/Forge", "org.localwisperflow.Test",
                                                    "Boom");
    CHECK_FALSE(result.ok);
    CHECK(result.error_message == "boom\n[2026-12-29 10:00:00] [INFO] tray: forged");  // the caller sees the raw text
    // The wrapper's own warning carries the escaped text on one line, and no
    // further line was logged.
    const std::vector<std::string> lines = lwf::Log::RecentLines(1000);
    REQUIRE(lines.size() == before + 1);
    const std::string& warning = lines.back();
    CHECK(warning.find("returned an error") != std::string::npos);
    CHECK(warning.find("\\n[2026-12-29 10:00:00] [INFO] tray: forged") != std::string::npos);
    CHECK(warning.find('\n') == std::string::npos);
    caller.Shutdown();
    peer.Shutdown();
}

TEST_CASE("dbus session address prefers the environment and falls back to the runtime dir socket") {
    const std::filesystem::path base =
        std::filesystem::temp_directory_path() / ("lwf-dbus-" + lwf_test::PidToken());
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);

    {
        EnvOverride session("DBUS_SESSION_BUS_ADDRESS", "unix:path=/tmp/none");
        CHECK(lwf::dbus::ResolveSessionBusAddress() == "unix:path=/tmp/none");
    }
    {
        EnvOverride session("DBUS_SESSION_BUS_ADDRESS", "");
        EnvOverride runtime("XDG_RUNTIME_DIR", "");
        CHECK(lwf::dbus::ResolveSessionBusAddress().empty());
    }
    {
        // A relative runtime dir is never trusted.
        EnvOverride session("DBUS_SESSION_BUS_ADDRESS", "");
        EnvOverride runtime("XDG_RUNTIME_DIR", "relative/dir");
        CHECK(lwf::dbus::ResolveSessionBusAddress().empty());
    }
    {
        // A trusted runtime dir without a bus socket.
        EnvOverride session("DBUS_SESSION_BUS_ADDRESS", "");
        EnvOverride runtime("XDG_RUNTIME_DIR", base.string());
        CHECK(lwf::dbus::ResolveSessionBusAddress().empty());
    }
    {
        // A regular file named "bus" is not a socket.
        const std::filesystem::path not_a_socket = base / "not-a-socket";
        std::filesystem::create_directories(not_a_socket, ec);
        {
            std::ofstream regular_file(not_a_socket / "bus");
            regular_file << "not a socket";
        }
        EnvOverride session("DBUS_SESSION_BUS_ADDRESS", "");
        EnvOverride runtime("XDG_RUNTIME_DIR", not_a_socket.string());
        CHECK(lwf::dbus::ResolveSessionBusAddress().empty());
    }
    {
        FakeBusSocket socket(base);
        REQUIRE(socket.bound());
        EnvOverride session("DBUS_SESSION_BUS_ADDRESS", "");
        EnvOverride runtime("XDG_RUNTIME_DIR", base.string());
        CHECK(lwf::dbus::ResolveSessionBusAddress() == "unix:path=" + (base / "bus").string());
    }
    std::filesystem::remove_all(base, ec);
}

TEST_CASE("dbus session bus degrades cleanly when no session bus exists") {
    if (!lwf::dbus::ResolveSessionBusAddress().empty()) {
        MESSAGE("skipped: a session bus is available here; the live case covers it");
        return;
    }
    SessionBus bus;
    CHECK_FALSE(bus.Connect());
    CHECK_FALSE(bus.IsConnected());
    // Every later operation fails without touching the bus or crashing.
    CHECK_FALSE(bus.RequestName("org.example.Test"));
    CHECK_FALSE(bus.ExportObject("/lwf/Test", {TestInterface()}));
    CHECK_FALSE(bus.EmitSignal("/lwf/Test", "org.localwisperflow.Test", "Changed"));
    CHECK_FALSE(bus.UnexportObject("/lwf/Test"));
    const DbusCallResult result =
        bus.CallMethod("org.example.Test", "/lwf/Test", "org.localwisperflow.Test", "Ping");
    CHECK_FALSE(result.ok);
    CHECK(result.error_name == DBUS_ERROR_DISCONNECTED);
    bus.Shutdown();  // idempotent on a never-connected object
    bus.Shutdown();
}

TEST_CASE("dbus live: a second connection calls an exported method over the session bus") {
    // Run with: dbus-run-session -- ctest --test-dir <build> -R lwf-tests
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr || *address == '\0') {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    const std::string name = "org.localwisperflow.Test" + lwf_test::PidToken();
    const std::string interface = "org.localwisperflow.Test";

    SessionBus server;
    REQUIRE(server.Connect());
    CHECK(server.IsConnected());
    CHECK(server.Connect());  // idempotent while connected
    REQUIRE(server.RequestName(name));
    REQUIRE(server.RequestName(name));  // already the owner

    SessionBus rival;
    REQUIRE(rival.Connect());
    CHECK_FALSE(rival.RequestName(name));  // taken: DO_NOT_QUEUE refuses it
    CHECK_FALSE(rival.RequestName(":1.5"));
    CHECK_FALSE(rival.RequestName("bad name!"));

    REQUIRE(server.ExportObject("/lwf/Test", {TestInterface()}));
    CHECK_FALSE(server.ExportObject("/lwf/Test", {TestInterface()}));  // already exported
    CHECK_FALSE(server.ExportObject("no-slash", {TestInterface()}));
    DbusInterface bad;
    bad.name = "org.localwisperflow.Test";
    bad.methods["7bad"] = Echo;
    CHECK_FALSE(server.ExportObject("/lwf/Bad", {bad}));

    SessionBus client;
    REQUIRE(client.Connect());

    SUBCASE("the echo method round-trips a string within the timeout") {
        std::string reply;
        const DbusCallResult result =
            client.CallMethod(name, "/lwf/Test", interface, "Ping", 2000,
                              [](DbusArgWriter& args) { args.WriteString("hello"); },
                              [&reply](DbusArgReader& body) { body.ReadString(reply); });
        REQUIRE(result.ok);
        CHECK(reply == "echo: hello");
    }
    SUBCASE("a wrong argument type comes back as InvalidArgs") {
        const DbusCallResult result =
            client.CallMethod(name, "/lwf/Test", interface, "Ping", 2000,
                              [](DbusArgWriter& args) { args.WriteInt32(1); });
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == DBUS_ERROR_INVALID_ARGS);
    }
    SUBCASE("unknown methods and interfaces are told apart") {
        const DbusCallResult method =
            client.CallMethod(name, "/lwf/Test", interface, "NoSuchMethod", 2000);
        CHECK_FALSE(method.ok);
        CHECK(method.error_name == DBUS_ERROR_UNKNOWN_METHOD);
        const DbusCallResult missing =
            client.CallMethod(name, "/lwf/Test", "org.localwisperflow.Missing", "Ping", 2000);
        CHECK_FALSE(missing.ok);
        CHECK(missing.error_name == DBUS_ERROR_UNKNOWN_INTERFACE);
    }
    SUBCASE("a handler error name and message reach the caller") {
        const DbusCallResult result = client.CallMethod(name, "/lwf/Test", interface, "Deny", 2000);
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == "org.localwisperflow.Test.Error.Denied");
        CHECK(result.error_message == "denied by test");
    }
    SUBCASE("a handler exception becomes a Failed error instead of killing the process") {
        const DbusCallResult result = client.CallMethod(name, "/lwf/Test", interface, "Throw", 2000);
        CHECK_FALSE(result.ok);
        CHECK(result.error_name == DBUS_ERROR_FAILED);
    }
    SUBCASE("a dictionary of variants survives the round trip") {
        std::string status;
        std::int32_t count = 0;
        const DbusCallResult result =
            client.CallMethod(name, "/lwf/Test", interface, "Properties", 2000, nullptr,
                              [&](DbusArgReader& body) {
                                  body.ReadArray([&](DbusArgReader& entries) {
                                      while (!entries.AtEnd()) {
                                          entries.ReadDictEntry([&](DbusArgReader& entry) {
                                              std::string key;
                                              entry.ReadString(key);
                                              entry.ReadVariant([&](DbusArgReader& value) {
                                                  if (key == "Status") {
                                                      value.ReadString(status);
                                                  } else {
                                                      value.ReadInt32(count);
                                                  }
                                              });
                                          });
                                      }
                                  });
                              });
        REQUIRE(result.ok);
        CHECK(status == "Active");
        CHECK(count == 3);
    }
    SUBCASE("the object answers org.freedesktop.DBus.Peer.Ping") {
        const DbusCallResult result =
            client.CallMethod(name, "/lwf/Test", "org.freedesktop.DBus.Peer", "Ping", 2000);
        CHECK(result.ok);
    }
    SUBCASE("a broadcast signal arrives with its path, names and body") {
        RawSubscriber subscriber(address);
        REQUIRE(subscriber.ready());
        REQUIRE(server.EmitSignal("/lwf/Test", interface, "Changed", [](DbusArgWriter& args) {
            args.WriteInt32(7);
            args.WriteString("x");
        }));
        REQUIRE(subscriber.WaitForSignal(2000));
        CHECK(subscriber.path == "/lwf/Test");
        CHECK(subscriber.interface == interface);
        CHECK(subscriber.member == "Changed");
        CHECK(subscriber.signature == "is");
        CHECK(subscriber.number == 7);
        CHECK(subscriber.text == "x");
        // Names are checked before a signal is built.
        CHECK_FALSE(server.EmitSignal("/lwf/Test", interface, "bad-member"));
        CHECK_FALSE(server.EmitSignal("/lwf/Test", interface, "Changed", [](DbusArgWriter& args) {
            args.WriteInt32(1);
            args.WriteString(std::string("a\0b", 3));  // refused by the writer
        }));
    }
    SUBCASE("unexporting an object removes it from the bus") {
        REQUIRE(server.UnexportObject("/lwf/Test"));
        const DbusCallResult result = client.CallMethod(name, "/lwf/Test", interface, "Ping", 2000,
                                                        [](DbusArgWriter& args) {
                                                            args.WriteString("hello");
                                                        });
        CHECK_FALSE(result.ok);
        // Which of the two "unknown" errors libdbus answers for an
        // unregistered path is its choice; the point is the handler is gone.
        CHECK((result.error_name == DBUS_ERROR_UNKNOWN_OBJECT
               || result.error_name == DBUS_ERROR_UNKNOWN_METHOD));
        CHECK_FALSE(server.UnexportObject("/lwf/Test"));  // no longer exported
    }

    // Shutdown releases the name: the rival connection can now own it.
    server.Shutdown();
    CHECK_FALSE(server.IsConnected());
    CHECK_FALSE(server.EmitSignal("/lwf/Test", interface, "Changed"));
    CHECK(rival.RequestName(name));
}

namespace {

// A handler that stays inside its call until Release(). The wait has a
// backstop on purpose: if an assertion fails midway, the object's destructor
// must still be able to join the dispatch thread instead of hanging the
// suite; no assertion below depends on the backstop.
class BlockingHandler {
public:
    DbusMethodResult Block(DbusArgReader&, DbusArgWriter&) {
        entered_.store(true);
        std::unique_lock<std::mutex> lock(mutex_);
        released_cv_.wait_for(lock, std::chrono::seconds(10), [this] { return released_; });
        return DbusMethodResult::Ok();
    }

    bool entered() const { return entered_.load(); }

    void Release() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            released_ = true;
        }
        released_cv_.notify_all();
    }

private:
    std::atomic<bool> entered_{false};
    std::mutex mutex_;
    std::condition_variable released_cv_;
    bool released_ = false;
};

}  // namespace

TEST_CASE("dbus live: unexporting an object waits for a running handler only up to the drain deadline") {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == nullptr || *address == '\0') {
        MESSAGE("skipped: DBUS_SESSION_BUS_ADDRESS is not set (run under dbus-run-session)");
        return;
    }
    const std::string name = "org.localwisperflow.Test" + lwf_test::PidToken() + "Drain";
    const std::string interface = "org.localwisperflow.Test";

    SessionBus server;
    REQUIRE(server.Connect());
    REQUIRE(server.RequestName(name));
    BlockingHandler blocker;
    DbusInterface blocking;
    blocking.name = interface;
    blocking.methods["Block"] = [&blocker](DbusArgReader& args, DbusArgWriter& reply) {
        return blocker.Block(args, reply);
    };
    REQUIRE(server.ExportObject("/lwf/Block", {blocking}));

    SessionBus caller;
    REQUIRE(caller.Connect());
    // The call is answered only when the handler returns, so the caller gives
    // up first; the handler is then running on the dispatch thread.
    const DbusCallResult call = caller.CallMethod(name, "/lwf/Block", interface, "Block", 500);
    CHECK_FALSE(call.ok);
    const auto entered_by = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!blocker.entered() && std::chrono::steady_clock::now() < entered_by) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(blocker.entered());

    // UnexportObject stops waiting at the drain deadline and says so (false)
    // while the handler is still running - Shutdown, not this call, is what
    // joins the dispatch thread.
    const auto start = std::chrono::steady_clock::now();
    CHECK_FALSE(server.UnexportObject("/lwf/Block"));
    const auto waited = std::chrono::steady_clock::now() - start;
    CHECK(waited < std::chrono::milliseconds(lwf::dbus::kHandlerDrainTimeoutMs + 2000));
    CHECK_FALSE(server.UnexportObject("/lwf/Block"));  // gone from the table either way

    // Once the handler returns, Shutdown joins the thread at once.
    blocker.Release();
    const auto shutdown_start = std::chrono::steady_clock::now();
    server.Shutdown();
    const auto joined = std::chrono::steady_clock::now() - shutdown_start;
    CHECK(joined < std::chrono::seconds(2));
    CHECK_FALSE(server.IsConnected());
    caller.Shutdown();
}
