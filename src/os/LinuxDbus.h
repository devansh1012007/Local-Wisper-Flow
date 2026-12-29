#pragma once

// Linux lane (issue #84, part 1 of 3): a reusable libdbus-1 session-bus
// wrapper. Generic D-Bus plumbing only - nothing tray-specific lives here;
// the StatusNotifierItem is built on top of it by the integrator.
//
// Compile-time gate: this header and LinuxDbus.cpp exist only when CMake
// found libdbus-1 (LWF_HAVE_DBUS). Nothing compiled without that define may
// include this header, so a build without the library never sees it.
//
// Contract:
//  - Never aborts the process. libdbus aborts (SIGABRT) on API misuse: an
//    invalid name, an invalid UTF-8 string, a container written against its
//    signature, a read past the end of a body. Every libdbus precondition is
//    therefore checked here first; every failure logs a Warning and returns
//    false. The process is never terminated on behalf of the bus.
//  - One private connection to the session bus, served by one dispatch thread
//    (dbus_connection_read_write_dispatch with a bounded timeout). Method
//    handlers run on that thread, one at a time, never concurrently.
//  - Threading: the lifecycle members (Connect, RequestName, AddMatch,
//    Shutdown and the destructor) belong to one owning thread and must not
//    run concurrently with each other. The operational members (ExportObject,
//    UnexportObject, EmitSignal, CallMethod, IsConnected) may be called from
//    any other thread at any time.
//  - No member may be called from inside a method handler of the SAME
//    connection except ExportObject and EmitSignal: handlers run on the
//    dispatch thread, and the blocking members (Shutdown, UnexportObject,
//    RequestName, CallMethod) would make that thread wait on itself. Those
//    members detect the dispatch thread and refuse with a Warning instead of
//    hanging.
//  - Shutdown is idempotent and safe on a never-connected or half-initialised
//    object. Order: the owned name released (while the dispatch thread still
//    completes calls), dispatch thread joined, objects unexported (so no
//    handler is running once Shutdown returns), connection closed and
//    unreferenced. UnexportObject alone waits for a running handler only up
//    to kHandlerDrainTimeoutMs and returns false when it gives up.

#include <dbus/dbus.h>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace lwf::dbus {

// ---- Naming rules (D-Bus specification, section "Valid Names") -----------
// Pure helpers: no bus, no connection, no library state. Every name handed
// to libdbus is checked with these first, because libdbus aborts the process
// on an invalid one.
//
// Bus names: at least two dot-separated elements, each non-empty, each only
// [A-Za-z0-9_-]; an element may start with a digit only in a unique name
// (":" prefix); at most 255 bytes. Interface names: at least two elements,
// each only [A-Za-z0-9_] and never starting with a digit; at most 255 bytes.
// Object paths: "/" or slash-separated non-empty elements of [A-Za-z0-9_],
// no trailing slash. Member names: 1..255 bytes of [A-Za-z0-9_], not
// starting with a digit. Error names follow the interface-name rule.
//
// These follow the specification exactly, which for ":" names is stricter
// than libdbus's validator (libdbus also accepts ":", ":1" and ":.b"). That
// is the safe direction: every name accepted here is accepted by libdbus,
// so none of them can trip its abort, and spec-strict names are accepted
// by every bus implementation.
bool IsValidBusName(const std::string& name);
bool IsValidObjectPath(const std::string& path);
bool IsValidInterfaceName(const std::string& name);
bool IsValidMemberName(const std::string& name);

// Session bus address, resolved WITHOUT libdbus's X11 autolaunch (which
// execs dbus-launch when $DISPLAY is set and no bus exists): the value of
// $DBUS_SESSION_BUS_ADDRESS when set, else "unix:path=$XDG_RUNTIME_DIR/bus"
// when that entry is a socket inside an absolute runtime directory owned by
// the effective user (the same trust rule SingleInstance applies). Returns
// "" when there is no session bus; Connect() then fails cleanly.
std::string ResolveSessionBusAddress();

// Cap SanitizeBusText applies unless given another one.
constexpr std::size_t kMaxBusTextLength = 256;

// Makes a bus-supplied string safe on one log line (issue #84 review: a
// peer's error message containing newlines forged further log lines, and the
// log feeds the crash-report tail). Control characters - C0 (including the
// newline, the tab, the carriage return and ESC), DEL and the C1 range - are
// replaced by their escapes ("\\n", "\\u001b", "\\u009b"); every other byte
// passes through unchanged (the bus guarantees valid UTF-8). The result is at
// most max_length bytes plus a trailing "..." when it was cut, and a cut never
// splits a UTF-8 sequence. Pure.
std::string SanitizeBusText(const std::string& text,
                            std::size_t max_length = kMaxBusTextLength);

// ---- Broadcast signals ------------------------------------------------------
class DbusArgReader;
// Handler for a subscribed broadcast signal (AddMatch): runs on the dispatch
// thread with a reader over the signal's body. The same rule as for a method
// handler applies - return at once; the blocking members refuse on that
// thread anyway.
using DbusSignalHandler = std::function<void(DbusArgReader& args)>;

// What a signal handler may need from the message beyond its body: the
// signal's object path ("" when it carries none) and the sender's unique name
// as the bus wrote it ("" when unknown). A portal request, for one, is
// answered by a Response signal whose only identifier is the path it is
// emitted on (issue #83).
struct DbusSignalInfo {
    std::string path;
    std::string sender;
};
// A signal handler that also receives the header; the DbusSignalHandler
// rules apply to it unchanged (dispatch thread, return at once).
using DbusSignalHandlerWithInfo = std::function<void(const DbusSignalInfo&, DbusArgReader&)>;

// The match rule AddMatch registers on the bus for a signal: a broadcast of
// `member` on `interface`, restricted - when `arg0` is not empty - to signals
// whose first body argument is that bus name (org.freedesktop.DBus
// NameOwnerChanged carries the changed name there) and - when `sender` is not
// empty - to signals from that connection (a unique name, or a well-known
// name whose owner the bus follows). Pure. Empty when a name is not valid:
// the rule is sent to the bus as one quoted string, so nothing unvalidated
// may go into it.
std::string BuildMatchRule(const std::string& interface, const std::string& member,
                           const std::string& arg0 = std::string(),
                           const std::string& sender = std::string());

// True when a delivered signal from `message_sender` satisfies a subscription
// for `subscribed_sender` ("" = any sender). The bus writes the sender's
// UNIQUE name into every message it delivers, so a unique name is compared
// as it is - and so is org.freedesktop.DBus, which is the bus daemon's unique
// name as well as its well-known one (the signals the bus itself sends carry
// it verbatim). Any other well-known name never appears as a sender: it is
// satisfied only by `owner`, the unique name of the connection the bus last
// reported as owning it ("" = no owner or none known, so nothing is
// accepted). Pure.
bool SignalSenderMatches(const std::string& subscribed_sender, const std::string& message_sender,
                         const std::string& owner);

// ---- Argument writer -----------------------------------------------------
// Appends a message body through a DBusMessageIter. Failures are sticky:
// once Failed() is true every further call returns false and Error() names
// the first cause. Strings must be valid UTF-8 without an embedded NUL
// (libdbus takes a const char*, so a NUL would silently truncate).
//
// Containers take a callback that writes the children through the sub-writer
// it receives. Each write is checked against the declared signature BEFORE
// libdbus is called (array elements, a variant's single value, a dict entry's
// basic key and exactly two fields), so a wrong callback fails here instead
// of aborting inside libdbus.
class DbusArgWriter {
public:
    // Attaches to the body of a message for appending.
    explicit DbusArgWriter(DBusMessage* message);

    DbusArgWriter(const DbusArgWriter&) = delete;
    DbusArgWriter& operator=(const DbusArgWriter&) = delete;

    bool WriteString(const std::string& value);
    bool WriteObjectPath(const std::string& value);  // validated with IsValidObjectPath
    bool WriteInt32(std::int32_t value);
    bool WriteUInt32(std::uint32_t value);
    bool WriteInt64(std::int64_t value);
    bool WriteBoolean(bool value);
    bool WriteDouble(double value);
    bool WriteByte(std::uint8_t value);
    bool WriteStringArray(const std::vector<std::string>& values);

    // element_signature / contained_signature is one complete type, e.g.
    // "s", "(ii)" or "{sv}" for an array of string->variant dict entries.
    bool WriteArray(const std::string& element_signature,
                    const std::function<void(DbusArgWriter&)>& fill);
    bool WriteStruct(const std::function<void(DbusArgWriter&)>& fill);
    bool WriteVariant(const std::string& contained_signature,
                      const std::function<void(DbusArgWriter&)>& fill);
    // Only valid inside an array of dict entries ("{...}" elements).
    bool WriteDictEntry(const std::function<void(DbusArgWriter&)>& fill);

    bool Failed() const;
    const std::string& Error() const;  // empty until Failed()

private:
    // Sticky failure shared by a writer and its sub-writers.
    struct State {
        bool failed = false;
        std::string error;
    };

    // Sub-writer for an open container; the parent closes or abandons it.
    DbusArgWriter(State& state, DBusMessageIter* iter, int container_type,
                  const std::string& expected_signature);

    bool AppendBasic(int type, const void* value);
    bool WriteContainer(int type, const char* signature,
                        const std::function<void(DbusArgWriter&)>& fill);
    bool CheckNext(int type);      // may `type` be written at this position?
    bool CheckComplete();          // is this level complete enough to close?
    void NoteWritten();            // one value finished at this level
    bool Fail(const std::string& what);

    std::unique_ptr<State> owned_state_;  // set on the top-level writer only
    State& state_;
    // INVARIANT: writes go through the very iterator object the parent will
    // close or abandon. libdbus keeps its write position inside that struct,
    // so a sub-writer must not work on a copy of it.
    DBusMessageIter owned_iter_{};  // used by the top-level writer only
    DBusMessageIter* iter_;
    int container_type_ = 0;   // 0 at the top level, else a DBUS_TYPE_* container code
    std::string expected_;     // signature this level's writes must follow ("" = free)
    std::size_t cursor_ = 0;   // bytes of expected_ consumed by the current value
    int writes_ = 0;           // values written at this level
};

// ---- Argument reader -----------------------------------------------------
// Reads a message body through a DBusMessageIter. Every successful read
// advances to the next argument. A read of the wrong type fails (sticky,
// like the writer) instead of returning garbage; a read past the end fails
// instead of tripping libdbus's abort. Containers recurse through a callback.
class DbusArgReader {
public:
    explicit DbusArgReader(DBusMessage* message);

    DbusArgReader(const DbusArgReader&) = delete;
    DbusArgReader& operator=(const DbusArgReader&) = delete;

    bool AtEnd() const;            // no argument at the current position
    int ArgType() const;           // DBUS_TYPE_* code, DBUS_TYPE_INVALID at the end
    std::string Signature() const; // signature of the current argument ("as", "i"), "" at the end

    bool ReadString(std::string& value);
    // A string of at most `max_bytes` bytes: a longer one fails (sticky)
    // before a copy is made for it, so a handler can bound what a caller's
    // string costs it.
    bool ReadString(std::string& value, std::size_t max_bytes);
    bool ReadObjectPath(std::string& value);
    bool ReadInt32(std::int32_t& value);
    bool ReadUInt32(std::uint32_t& value);
    bool ReadInt64(std::int64_t& value);
    bool ReadBoolean(bool& value);
    bool ReadDouble(double& value);
    bool ReadByte(std::uint8_t& value);
    bool ReadStringArray(std::vector<std::string>& values);
    bool Skip();                   // advance past the current argument

    // The callback reads the container's children through the sub-reader it
    // receives; the parent then advances past the container. Inside an array
    // or a struct, loop with AtEnd()/Skip(); a variant holds exactly one value.
    bool ReadArray(const std::function<void(DbusArgReader&)>& read);
    bool ReadStruct(const std::function<void(DbusArgReader&)>& read);
    bool ReadVariant(const std::function<void(DbusArgReader&)>& read);
    bool ReadDictEntry(const std::function<void(DbusArgReader&)>& read);

    bool Failed() const;
    const std::string& Error() const;  // empty until Failed()

private:
    // Sticky failure shared by a reader and its sub-readers.
    struct State {
        bool failed = false;
        std::string error;
    };

    DbusArgReader(State& state, DBusMessageIter* iter);

    bool ReadBasic(int type, void* value);
    bool ReadContainer(int container_type, const std::function<void(DbusArgReader&)>& read);
    void Advance();
    bool Fail(const std::string& what);

    std::unique_ptr<State> owned_state_;  // set on the top-level reader only
    State& state_;
    DBusMessageIter owned_iter_{};  // used by the top-level reader only
    // The C inspection calls take a non-const iterator.
    DBusMessageIter* iter_;
    bool valid_ = false;  // a reader without a message sees an empty body
};

// Writes the body of an outgoing message (signals, method calls).
using DbusArgAppender = std::function<void(DbusArgWriter&)>;
// Reads the body of a reply.
using DbusReplyReader = std::function<void(DbusArgReader&)>;

// What a method handler returns: success, or an error name plus message.
struct DbusMethodResult {
    static DbusMethodResult Ok();
    static DbusMethodResult Error(std::string name, std::string message);
    static DbusMethodResult InvalidArgs(const std::string& message);  // wrong argument types
    static DbusMethodResult Failed(const std::string& message);       // org.freedesktop.DBus.Error.Failed

    bool IsError() const { return !error_name.empty(); }

    // error_name must satisfy IsValidInterfaceName (the error-name rule);
    // the wrapper substitutes org.freedesktop.DBus.Error.Failed otherwise.
    std::string error_name;     // empty on success
    std::string error_message;
};

// Receives the call's arguments and writes the reply body. Runs on the
// dispatch thread. Exceptions escaping a handler are caught by the wrapper
// and returned to the caller as org.freedesktop.DBus.Error.Failed.
using DbusMethodHandler = std::function<DbusMethodResult(DbusArgReader& args, DbusArgWriter& reply)>;

// One exported interface: its name and its methods by member name.
struct DbusInterface {
    std::string name;
    std::map<std::string, DbusMethodHandler> methods;
};

// Outcome of CallMethod: ok, or the error name and message the peer returned
// (or the libdbus error name for a local failure such as a timeout).
struct DbusCallResult {
    bool ok = false;
    std::string error_name;
    std::string error_message;
};

// Call timeout used when CallMethod is not given one.
constexpr int kDefaultCallTimeoutMs = 2000;

// How long UnexportObject waits for a handler of the object that is still
// running when the object is removed. A handler that outlives it is logged
// and left to finish on its own; Shutdown() still joins the dispatch thread
// before anything the handler could touch is freed, so a stop is bounded by
// this deadline plus the handler's own remaining run time - never by an
// unbounded wait inside UnexportObject itself.
constexpr int kHandlerDrainTimeoutMs = 2000;
// Bound on the Hello round trip Connect() performs (the connection timeout
// when the caller gives none).
constexpr int kConnectTimeoutMs = 3000;

// ---- Session-bus connection ----------------------------------------------
class SessionBus {
public:
    SessionBus() = default;
    ~SessionBus();  // Shutdown()

    SessionBus(const SessionBus&) = delete;
    SessionBus& operator=(const SessionBus&) = delete;

    // Opens a private connection to the session bus (ResolveSessionBusAddress),
    // says Hello and starts the dispatch thread. Idempotent while connected.
    // False (with one Warning naming the cause) when there is no session bus,
    // the connection could not be opened, or the bus did not answer the Hello
    // within timeout_ms - a hung bus must not hold the daemon's main thread
    // (libdbus's own Hello waits for its fixed internal timeout, measured at
    // 69 s). A failed attempt leaves nothing behind; a later Connect() starts
    // over.
    bool Connect(int timeout_ms = kConnectTimeoutMs);

    bool IsConnected() const;

    // Owns a well-known name with DBUS_NAME_FLAG_DO_NOT_QUEUE: false when the
    // name is invalid, is a unique name (":" prefix), is already owned by
    // another connection, a different name is already owned here (one name
    // per connection), or the bus did not answer within the call timeout.
    // The name is released by Shutdown().
    bool RequestName(const std::string& name);

    // Routes method calls for `path` to the handlers of `interfaces`. False
    // when the path or an interface/method name is invalid or the path is
    // already exported. Once UnexportObject() returns, no new handler of this
    // object starts; when it returns true, none is running either (a false
    // return means a handler outlived kHandlerDrainTimeoutMs). Shutdown()
    // guarantees that no handler at all is running once it returns.
    bool ExportObject(const std::string& path, const std::vector<DbusInterface>& interfaces);
    bool UnexportObject(const std::string& path);

    // Queues a broadcast signal; the dispatch thread writes it out within its
    // timeout. `append` may be empty for a signal without arguments.
    bool EmitSignal(const std::string& path, const std::string& interface,
                    const std::string& member, const DbusArgAppender& append = nullptr);

    // Subscribes to the broadcast signals of BuildMatchRule(interface, member,
    // arg0, sender); `handler` runs on the dispatch thread once per delivered
    // signal. The sender is checked here as well as by the bus's match rule
    // (SignalSenderMatches): a bus that does not honour match rules must not
    // be able to feed a subscription from another connection. A well-known
    // `sender` is followed across owner changes - the wrapper also
    // subscribes to the bus's NameOwnerChanged for the name and asks
    // GetNameOwner once - so the rule and the check both keep working when
    // the name changes owner. False (with a Warning) when a name is invalid,
    // `handler` is empty, nothing is connected or the bus refused the rule or
    // did not answer GetNameOwner. Subscriptions end with Shutdown(); several
    // may share one rule.
    bool AddMatch(const std::string& interface, const std::string& member,
                  const DbusSignalHandler& handler, const std::string& arg0 = std::string(),
                  const std::string& sender = std::string());

    // AddMatch for a handler that also receives the signal's object path and
    // sender (DbusSignalInfo); otherwise the same contract as AddMatch.
    bool AddMatchWithInfo(const std::string& interface, const std::string& member,
                          const DbusSignalHandlerWithInfo& handler,
                          const std::string& arg0 = std::string(),
                          const std::string& sender = std::string());

    // Blocking method call bounded by timeout_ms, from a non-dispatch thread.
    // An error reply is logged here at Warning unless log_reply_error is
    // false, for a caller that reports the failure itself with a line of its
    // own (the tray's host probe, whose "no tray host" Info line is meant to
    // be the only one). Local failures are always logged.
    DbusCallResult CallMethod(const std::string& destination, const std::string& path,
                              const std::string& interface, const std::string& member,
                              int timeout_ms = kDefaultCallTimeoutMs,
                              const DbusArgAppender& append = nullptr,
                              const DbusReplyReader& read_reply = nullptr,
                              bool log_reply_error = true);

    void Shutdown();

private:
    struct ExportedObject {
        // interface name -> (member name -> handler)
        std::map<std::string, std::map<std::string, DbusMethodHandler>> interfaces;
    };

    static DBusHandlerResult OnMessage(DBusConnection* connection, DBusMessage* message, void* user_data);
    static DBusHandlerResult OnAnyMessage(DBusConnection* connection, DBusMessage* message, void* user_data);
    static const DBusObjectPathVTable& VTable();
    DBusHandlerResult Dispatch(DBusMessage* message);
    DBusHandlerResult RouteSignal(DBusMessage* message);  // the filter: signals to their subscribers
    // Follows the owner of a well-known sender name from the bus's own
    // NameOwnerChanged, before the subscriptions are matched. Caller holds
    // match_mutex_.
    void FollowNameOwners(DBusMessage* message, const char* sender, const char* arg0);
    // The AddMatch round trip for `rule`, once per rule and connection.
    bool InstallMatchRule(const std::string& rule);
    // Both AddMatch shapes: exactly one of the two handlers is set.
    bool AddMatchImpl(const std::string& interface, const std::string& member,
                      const DbusSignalHandler& handler,
                      const DbusSignalHandlerWithInfo& info_handler, const std::string& arg0,
                      const std::string& sender);
    void AnswerPeer(DBusMessage* call, const char* member);
    void ReplyWithError(DBusMessage* call, const std::string& name, const std::string& message);
    void SendOrLog(DBusMessage* call, DBusMessage* reply);
    void FinishHandler();  // one in-flight handler returned
    void RunDispatch();
    bool OnDispatchThread() const;  // true inside a handler: blocking members refuse
    bool SendReply(DBusMessage* reply);
    DbusCallResult SendWithReply(DBusMessage* call, int timeout_ms, const DbusReplyReader& read_reply,
                                 bool log_reply_error = true);
    bool SayHello(int timeout_ms);  // the org.freedesktop.DBus.Hello round trip
    bool ReleaseName(const std::string& name);

    DBusConnection* connection_ = nullptr;
    std::string owned_name_;
    std::atomic<bool> stop_{false};
    std::thread dispatch_thread_;
    std::atomic<std::thread::id> dispatch_id_{};  // RunDispatch's thread while it runs

    // INVARIANT: handlers are looked up under objects_mutex_ and run with it
    // released; in_flight_ counts the running ones so UnexportObject can
    // wait for them.
    std::mutex objects_mutex_;
    std::condition_variable idle_cv_;
    std::map<std::string, ExportedObject> objects_;
    int in_flight_ = 0;  // guarded by objects_mutex_

    // One AddMatch subscription: what it was registered for and its handler.
    struct Subscription {
        std::string interface;
        std::string member;
        std::string arg0;    // "" = any first argument
        std::string sender;  // "" = any sender; else what the rule and the filter require
        DbusSignalHandler handler;            // set by AddMatch
        DbusSignalHandlerWithInfo info_handler;  // set by AddMatchWithInfo (then handler is empty)
    };
    // The connection that owns a well-known name some subscription names as
    // its sender, as the bus last reported it.
    struct NameOwner {
        std::string unique;         // "" = no owner, or none known yet
        std::uint64_t changes = 0;  // NameOwnerChanged signals applied for the name
    };
    // INVARIANT: the filter copies the handlers it will run under this lock
    // and runs them with it released, so AddMatch may run concurrently.
    std::mutex match_mutex_;
    std::vector<Subscription> subscriptions_;
    std::map<std::string, NameOwner> name_owners_;
    std::set<std::string> match_rules_;  // the rules the bus holds for this connection
    std::atomic<bool> sender_drop_logged_{false};  // one Warning per connection for a dropped signal
};

}  // namespace lwf::dbus
