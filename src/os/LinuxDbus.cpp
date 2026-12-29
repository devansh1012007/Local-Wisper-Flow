#include "os/LinuxDbus.h"

#include "core/Log.h"

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <utility>

namespace lwf::dbus {
namespace {

// DECISION: the dispatch timeout bounds two things at once - how long
// Shutdown waits for the dispatch thread, and how long a signal queued from
// another thread waits before it is written (libdbus only polls for readable
// data while it is idle, so a send from another thread is noticed on the next
// iteration). 100 ms keeps both imperceptible at ten wakeups per second.
constexpr int kDispatchTimeoutMs = 100;

// Bound on the org.freedesktop.DBus RequestName/ReleaseName round trips: a
// hung bus must not stall startup or shutdown for libdbus's 25 s default.
constexpr int kNameCallTimeoutMs = 2000;

using MessagePtr = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;

void Warn(const std::string& what) {
    lwf::Log::Warning("dbus: " + what);
}

std::string ErrorText(const DBusError& error) {
    if (error.message != nullptr && *error.message != '\0') {
        return error.message;
    }
    if (error.name != nullptr && *error.name != '\0') {
        return error.name;
    }
    return "unknown error";
}

bool IsDigit(char c) {
    return c >= '0' && c <= '9';
}

bool IsAsciiAlphanumeric(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || IsDigit(c);
}

bool IsBusNameElementChar(char c) {
    return IsAsciiAlphanumeric(c) || c == '_' || c == '-';
}

// Interface names, object path elements and member names all use this
// alphabet.
bool IsAlphanumericOrUnderscore(char c) {
    return IsAsciiAlphanumeric(c) || c == '_';
}

// Shared rule of bus and interface names (spec: "Valid Names"): non-empty
// dot-separated elements, at least two of them, at most
// DBUS_MAXIMUM_NAME_LENGTH bytes. `unique` names start with ':' and may
// begin an element with a digit; `allow_hyphen` selects the bus-name alphabet.
bool IsValidDottedName(const std::string& name, bool allow_hyphen, bool unique) {
    if (name.empty() || name.size() > DBUS_MAXIMUM_NAME_LENGTH) {
        return false;
    }
    const std::size_t first = unique ? 1 : 0;
    if (name.size() <= first) {
        return false;  // ":" alone
    }
    int elements = 0;
    std::size_t position = first;
    while (true) {
        const std::size_t dot = name.find('.', position);
        const std::size_t end = dot == std::string::npos ? name.size() : dot;
        if (end == position) {
            return false;  // leading, trailing or doubled dot: empty element
        }
        for (std::size_t i = position; i < end; ++i) {
            const char c = name[i];
            if (!(allow_hyphen ? IsBusNameElementChar(c) : IsAlphanumericOrUnderscore(c))) {
                return false;
            }
            if (i == position && IsDigit(c) && !unique) {
                return false;  // only unique names may start an element with a digit
            }
        }
        ++elements;
        if (end == name.size()) {
            return elements >= 2;
        }
        position = end + 1;
    }
}

// Type code a signature character denotes ('(' and '{' are the textual
// forms of the STRUCT and DICT_ENTRY codes).
int SignatureCharCode(char c) {
    if (c == '(') {
        return DBUS_TYPE_STRUCT;
    }
    if (c == '{') {
        return DBUS_TYPE_DICT_ENTRY;
    }
    return static_cast<int>(c);
}

std::string TypeName(int type) {
    if (type == DBUS_TYPE_INVALID) {
        return "end of body";
    }
    if (type == DBUS_TYPE_STRUCT) {
        return "struct";
    }
    if (type == DBUS_TYPE_DICT_ENTRY) {
        return "dict entry";
    }
    return std::string("'") + static_cast<char>(type) + "'";
}

// Length in bytes of the complete type starting at signature[pos]; 0 when
// pos is out of range (signatures are validated before this runs).
std::size_t CompleteTypeLength(const std::string& signature, std::size_t pos) {
    if (pos >= signature.size()) {
        return 0;
    }
    const char c = signature[pos];
    if (c == 'a') {
        const std::size_t element = CompleteTypeLength(signature, pos + 1);
        return element == 0 ? 0 : 1 + element;
    }
    if (c == '(' || c == '{') {
        const char close = c == '(' ? ')' : '}';
        int depth = 0;
        for (std::size_t i = pos; i < signature.size(); ++i) {
            if (signature[i] == c) {
                ++depth;
            } else if (signature[i] == close) {
                --depth;
                if (depth == 0) {
                    return i - pos + 1;
                }
            }
        }
        return 0;
    }
    return 1;
}

// Signature of the children of the complete type `container`: "(ii)" -> "ii",
// "{sv}" -> "sv", "as" -> "s", "vs" -> "s".
std::string InnerSignature(const std::string& container) {
    const std::size_t length = CompleteTypeLength(container, 0);
    if (length == 0 || length > container.size()) {
        return std::string();
    }
    if (container[0] == '(' || container[0] == '{') {
        return container.substr(1, length - 2);
    }
    return container.substr(1, length - 1);
}

// True when `signature` is exactly one complete type ("s", "(ii)", "a{sv}").
bool IsSingleCompleteType(const std::string& signature) {
    if (signature.empty()) {
        return false;
    }
    DBusError error;
    dbus_error_init(&error);
    const dbus_bool_t valid = dbus_signature_validate_single(signature.c_str(), &error);
    dbus_error_free(&error);
    return valid != FALSE;
}

bool IsUsableText(const std::string& text) {
    if (text.find('\0') != std::string::npos) {
        return false;
    }
    DBusError error;
    dbus_error_init(&error);
    const dbus_bool_t valid = dbus_validate_utf8(text.c_str(), &error);
    dbus_error_free(&error);
    return valid != FALSE;
}

// libdbus must be told once per process that it is used from several
// threads; every other call is undefined before that. The flag is set only
// on success so a failed attempt (out of memory) is retried on the next
// connection instead of disabling D-Bus for the rest of the process.
bool EnsureThreading() {
    static std::mutex mutex;
    static bool ready = false;
    std::lock_guard<std::mutex> lock(mutex);
    if (ready) {
        return true;
    }
    if (!dbus_threads_init_default()) {
        Warn("dbus_threads_init_default() failed");
        return false;
    }
    ready = true;
    return true;
}

// A caller waiting for a method reply. The dispatch thread completes the
// call and signals it; the state is shared through a heap box so that it
// outlives a caller that gave up on its timeout while the completion is
// still being delivered.
struct PendingWait {
    std::mutex mutex;
    std::condition_variable changed;
    bool done = false;
};

void OnPendingCallCompleted(DBusPendingCall*, void* user_data) {
    auto& wait = *static_cast<std::shared_ptr<PendingWait>*>(user_data);
    std::lock_guard<std::mutex> lock(wait->mutex);
    wait->done = true;
    wait->changed.notify_all();
}

void FreePendingWaitBox(void* user_data) {
    delete static_cast<std::shared_ptr<PendingWait>*>(user_data);
}

}  // namespace

// ---- Naming rules ---------------------------------------------------------

bool IsValidBusName(const std::string& name) {
    if (name.empty()) {
        return false;
    }
    return IsValidDottedName(name, /*allow_hyphen=*/true, /*unique=*/name[0] == ':');
}

bool IsValidInterfaceName(const std::string& name) {
    return IsValidDottedName(name, /*allow_hyphen=*/false, /*unique=*/false);
}

bool IsValidObjectPath(const std::string& path) {
    if (path.empty() || path[0] != '/') {
        return false;
    }
    if (path.size() == 1) {
        return true;  // the root path is the only path that may end in '/'
    }
    std::size_t position = 1;
    while (true) {
        const std::size_t slash = path.find('/', position);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        if (end == position) {
            return false;  // empty element: "//" or a trailing '/'
        }
        for (std::size_t i = position; i < end; ++i) {
            if (!IsAlphanumericOrUnderscore(path[i])) {
                return false;
            }
        }
        if (end == path.size()) {
            return true;
        }
        position = end + 1;
    }
}

bool IsValidMemberName(const std::string& name) {
    if (name.empty() || name.size() > DBUS_MAXIMUM_NAME_LENGTH || IsDigit(name[0])) {
        return false;
    }
    for (const char c : name) {
        if (!IsAlphanumericOrUnderscore(c)) {
            return false;
        }
    }
    return true;
}

std::string ResolveSessionBusAddress() {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address != nullptr && *address != '\0') {
        return address;
    }
    // SECURITY: same trust rule as SingleInstance's lock directory - only an
    // absolute directory owned by the effective user, never a relative or
    // foreign-owned path that a hostile environment could plant.
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (runtime == nullptr || runtime[0] != '/') {
        return std::string();
    }
    struct stat st {};
    if (::stat(runtime, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
        return std::string();
    }
    const std::string bus = std::string(runtime) + "/bus";
    if (::stat(bus.c_str(), &st) != 0 || !S_ISSOCK(st.st_mode)) {
        return std::string();
    }
    return "unix:path=" + bus;
}

std::string SanitizeBusText(const std::string& text, std::size_t max_length) {
    static const char* const kHex = "0123456789abcdef";
    const auto is_continuation = [](unsigned char c) { return (c & 0xc0) == 0x80; };
    std::string safe;
    safe.reserve(text.size());
    std::size_t kept = 0;  // bytes of the original kept so far
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        // A UTF-8 sequence is escaped or copied whole.
        std::size_t length = 1;
        unsigned code_point = c;
        if (c >= 0xc2 && c <= 0xdf && i + 1 < text.size() && is_continuation(text[i + 1])) {
            length = 2;
            code_point = (c & 0x1f) << 6 | (text[i + 1] & 0x3f);
        } else if (c >= 0xe0 && c <= 0xef && i + 2 < text.size() && is_continuation(text[i + 1]) &&
                   is_continuation(text[i + 2])) {
            length = 3;
            code_point = (c & 0x0f) << 12 | (text[i + 1] & 0x3f) << 6 | (text[i + 2] & 0x3f);
        } else if (c >= 0xf0 && c <= 0xf4 && i + 3 < text.size() && is_continuation(text[i + 1]) &&
                   is_continuation(text[i + 2]) && is_continuation(text[i + 3])) {
            length = 4;
            code_point = (c & 0x07) << 18 | (text[i + 1] & 0x3f) << 12 | (text[i + 2] & 0x3f) << 6 |
                         (text[i + 3] & 0x3f);
        }
        const bool control = code_point < 0x20 || code_point == 0x7f ||
                             (code_point >= 0x80 && code_point <= 0x9f);
        if (!control && kept + length > max_length) {
            break;  // the cap ends here; the caller appends the marker
        }
        if (control) {
            switch (code_point) {
                case '\n':
                    safe += "\\n";
                    break;
                case '\r':
                    safe += "\\r";
                    break;
                case '\t':
                    safe += "\\t";
                    break;
                default:
                    safe += "\\u";
                    safe += kHex[(code_point >> 12) & 0xf];
                    safe += kHex[(code_point >> 8) & 0xf];
                    safe += kHex[(code_point >> 4) & 0xf];
                    safe += kHex[code_point & 0xf];
                    break;
            }
        } else {
            safe.append(text, i, length);
        }
        kept += length;
        i += length;
    }
    if (kept < text.size()) {
        safe += "...";
    }
    return safe;
}

std::string BuildMatchRule(const std::string& interface, const std::string& member,
                           const std::string& arg0, const std::string& sender) {
    if (!IsValidInterfaceName(interface) || !IsValidMemberName(member) ||
        (!arg0.empty() && !IsValidBusName(arg0)) ||
        (!sender.empty() && !IsValidBusName(sender))) {
        return std::string();
    }
    std::string rule = "type='signal'";
    if (!sender.empty()) {
        rule += ",sender='" + sender + "'";
    }
    rule += ",interface='" + interface + "',member='" + member + "'";
    if (!arg0.empty()) {
        rule += ",arg0='" + arg0 + "'";
    }
    return rule;
}

bool SignalSenderMatches(const std::string& subscribed_sender, const std::string& message_sender,
                         const std::string& owner) {
    if (subscribed_sender.empty()) {
        return true;
    }
    if (message_sender.empty()) {
        return false;  // a sender restriction cannot be verified without a sender
    }
    // SECURITY: org.freedesktop.DBus is the bus daemon's unique name as well
    // as its well-known one, so it is compared verbatim like a unique name -
    // the one sender a forged signal from another connection can never carry
    // through the bus's own SENDER field.
    if (subscribed_sender[0] == ':' || subscribed_sender == DBUS_SERVICE_DBUS) {
        return subscribed_sender == message_sender;
    }
    // A well-known name: only the connection the bus last reported as its
    // owner. An unknown owner accepts nothing (a stale or missing owner must
    // never widen into "any sender").
    return !owner.empty() && owner == message_sender;
}

// ---- Argument writer ------------------------------------------------------

DbusArgWriter::DbusArgWriter(DBusMessage* message)
    : owned_state_(std::make_unique<State>()), state_(*owned_state_), iter_(&owned_iter_) {
    // init_append cannot fail; only a missing message is refused here.
    if (message == nullptr) {
        Fail("no message to append to");
        return;
    }
    dbus_message_iter_init_append(message, iter_);
}

DbusArgWriter::DbusArgWriter(State& state, DBusMessageIter* iter, int container_type,
                             const std::string& expected_signature)
    : state_(state), iter_(iter), container_type_(container_type), expected_(expected_signature) {}

bool DbusArgWriter::WriteString(const std::string& value) {
    if (state_.failed) {
        return false;
    }
    if (value.find('\0') != std::string::npos) {
        return Fail("a D-Bus string must not contain a NUL byte");
    }
    if (!IsUsableText(value)) {
        return Fail("a D-Bus string must be valid UTF-8");
    }
    const char* text = value.c_str();
    return AppendBasic(DBUS_TYPE_STRING, &text);
}

bool DbusArgWriter::WriteObjectPath(const std::string& value) {
    if (state_.failed) {
        return false;
    }
    if (!IsValidObjectPath(value)) {
        return Fail("'" + value + "' is not a valid object path");
    }
    const char* text = value.c_str();
    return AppendBasic(DBUS_TYPE_OBJECT_PATH, &text);
}

bool DbusArgWriter::WriteInt32(std::int32_t value) {
    dbus_int32_t raw = value;
    return AppendBasic(DBUS_TYPE_INT32, &raw);
}

bool DbusArgWriter::WriteUInt32(std::uint32_t value) {
    dbus_uint32_t raw = value;
    return AppendBasic(DBUS_TYPE_UINT32, &raw);
}

bool DbusArgWriter::WriteInt64(std::int64_t value) {
    dbus_int64_t raw = value;
    return AppendBasic(DBUS_TYPE_INT64, &raw);
}

bool DbusArgWriter::WriteBoolean(bool value) {
    dbus_bool_t raw = value ? TRUE : FALSE;
    return AppendBasic(DBUS_TYPE_BOOLEAN, &raw);
}

bool DbusArgWriter::WriteDouble(double value) {
    return AppendBasic(DBUS_TYPE_DOUBLE, &value);
}

bool DbusArgWriter::WriteByte(std::uint8_t value) {
    unsigned char raw = value;  // DBUS_TYPE_BYTE takes an unsigned char
    return AppendBasic(DBUS_TYPE_BYTE, &raw);
}

bool DbusArgWriter::WriteStringArray(const std::vector<std::string>& values) {
    return WriteArray("s", [&values](DbusArgWriter& element) {
        for (const std::string& value : values) {
            element.WriteString(value);
        }
    });
}

bool DbusArgWriter::WriteArray(const std::string& element_signature,
                               const std::function<void(DbusArgWriter&)>& fill) {
    if (state_.failed) {
        return false;
    }
    // "a" + element must be ONE complete type: this rejects "", "ii" and
    // "sv" (not a single type) and accepts "s", "(ii)" and "{sv}".
    if (!IsSingleCompleteType("a" + element_signature)) {
        return Fail("'" + element_signature + "' is not a single complete type for an array element");
    }
    return WriteContainer(DBUS_TYPE_ARRAY, element_signature.c_str(), fill);
}

bool DbusArgWriter::WriteStruct(const std::function<void(DbusArgWriter&)>& fill) {
    return WriteContainer(DBUS_TYPE_STRUCT, nullptr, fill);
}

bool DbusArgWriter::WriteVariant(const std::string& contained_signature,
                                 const std::function<void(DbusArgWriter&)>& fill) {
    if (state_.failed) {
        return false;
    }
    if (!IsSingleCompleteType(contained_signature)) {
        return Fail("'" + contained_signature + "' is not a single complete type for a variant");
    }
    return WriteContainer(DBUS_TYPE_VARIANT, contained_signature.c_str(), fill);
}

bool DbusArgWriter::WriteDictEntry(const std::function<void(DbusArgWriter&)>& fill) {
    if (state_.failed) {
        return false;
    }
    if (container_type_ != DBUS_TYPE_ARRAY) {
        return Fail("a dict entry is only valid inside an array");
    }
    return WriteContainer(DBUS_TYPE_DICT_ENTRY, nullptr, fill);
}

bool DbusArgWriter::Failed() const {
    return state_.failed;
}

const std::string& DbusArgWriter::Error() const {
    return state_.error;
}

bool DbusArgWriter::AppendBasic(int type, const void* value) {
    if (state_.failed || !CheckNext(type)) {
        return false;
    }
    if (!dbus_message_iter_append_basic(iter_, type, value)) {
        return Fail("out of memory while appending an argument");
    }
    NoteWritten();
    return true;
}

bool DbusArgWriter::WriteContainer(int type, const char* signature,
                                   const std::function<void(DbusArgWriter&)>& fill) {
    if (state_.failed || !CheckNext(type)) {
        return false;
    }
    // INVARIANT: every child write is checked against a signature before
    // libdbus sees it, so a wrong callback fails here instead of aborting
    // inside libdbus. Arrays and variants are constrained by their declared
    // signature; structs and dict entries by the signature their parent
    // expects for them (free-form when the parent has none).
    std::string child_expected;
    if (!expected_.empty()) {
        const std::string own = expected_.substr(cursor_);
        const std::size_t length = CompleteTypeLength(own, 0);
        const std::string wanted = own.substr(0, length);
        if (type == DBUS_TYPE_ARRAY) {
            // An array's element type is part of the enclosing signature
            // ("(as)" describes an array of strings), so the declared element
            // type must be the one the enclosing signature names.
            const std::string declared = std::string("a") + (signature != nullptr ? signature : "");
            if (wanted != declared) {
                return Fail("the signature '" + expected_ + "' expects " + wanted + " here, not "
                            + declared);
            }
            child_expected = signature;
        } else if (type == DBUS_TYPE_VARIANT) {
            // What a variant holds is not described by the enclosing signature.
            child_expected = signature;
        } else {
            child_expected = InnerSignature(wanted);
        }
    } else if (signature != nullptr) {
        child_expected = signature;
    }
    DBusMessageIter sub;
    if (!dbus_message_iter_open_container(iter_, type, signature, &sub)) {
        return Fail("out of memory while opening a container");
    }
    DbusArgWriter child(state_, &sub, type, child_expected);
    // libdbus requires close or abandon exactly once per open container, so
    // an exception from the callback abandons the container before it escapes.
    try {
        fill(child);
    } catch (...) {
        dbus_message_iter_abandon_container(iter_, &sub);
        throw;
    }
    if (state_.failed || !child.CheckComplete()) {
        dbus_message_iter_abandon_container(iter_, &sub);
        return false;
    }
    if (!dbus_message_iter_close_container(iter_, &sub)) {
        return Fail("out of memory while closing a container");
    }
    NoteWritten();
    return true;
}

bool DbusArgWriter::CheckNext(int type) {
    if (container_type_ == DBUS_TYPE_DICT_ENTRY && writes_ == 0 && !dbus_type_is_basic(type)) {
        return Fail("the key of a dict entry must be a basic type");
    }
    if (expected_.empty()) {
        return true;
    }
    if (cursor_ >= expected_.size()) {
        return Fail(container_type_ == DBUS_TYPE_VARIANT
                        ? "a variant holds exactly one value"
                        : "more values than the signature '" + expected_ + "' allows");
    }
    const int wanted = SignatureCharCode(expected_[cursor_]);
    if (wanted != type) {
        return Fail("the signature '" + expected_ + "' expects " + TypeName(wanted)
                    + " at position " + std::to_string(cursor_) + ", not " + TypeName(type));
    }
    return true;
}

bool DbusArgWriter::CheckComplete() {
    // An array repeats its element signature and wraps its cursor after
    // every element, so only the other levels must have consumed theirs.
    if (container_type_ != DBUS_TYPE_ARRAY && !expected_.empty() && cursor_ != expected_.size()) {
        return Fail("the signature '" + expected_ + "' is not fully written ("
                    + std::to_string(cursor_) + " of " + std::to_string(expected_.size())
                    + " bytes)");
    }
    if (container_type_ == DBUS_TYPE_STRUCT && writes_ == 0) {
        return Fail("a struct must have at least one field");
    }
    if (container_type_ == DBUS_TYPE_DICT_ENTRY && writes_ != 2) {
        return Fail("a dict entry must have exactly a key and a value");
    }
    if (container_type_ == DBUS_TYPE_VARIANT && writes_ != 1) {
        return Fail("a variant must hold exactly one value");
    }
    return true;
}

void DbusArgWriter::NoteWritten() {
    ++writes_;
    if (expected_.empty()) {
        return;
    }
    cursor_ += CompleteTypeLength(expected_, cursor_);
    // An array repeats its element signature; every other level walks its
    // signature once.
    if (container_type_ == DBUS_TYPE_ARRAY && cursor_ >= expected_.size()) {
        cursor_ = 0;
    }
}

bool DbusArgWriter::Fail(const std::string& what) {
    if (!state_.failed) {
        state_.failed = true;
        state_.error = what;
        Warn(what);
    }
    return false;
}

// ---- Argument reader ------------------------------------------------------

DbusArgReader::DbusArgReader(DBusMessage* message)
    : owned_state_(std::make_unique<State>()), state_(*owned_state_), iter_(&owned_iter_) {
    // A FALSE return means "no arguments": the iterator then sits at the
    // end, which is an empty body, not an error. Without a message the
    // reader never touches libdbus and reports an empty body.
    if (message != nullptr) {
        dbus_message_iter_init(message, iter_);
        valid_ = true;
    }
}

DbusArgReader::DbusArgReader(State& state, DBusMessageIter* iter)
    : state_(state), iter_(iter), valid_(true) {}

bool DbusArgReader::AtEnd() const {
    return ArgType() == DBUS_TYPE_INVALID;
}

int DbusArgReader::ArgType() const {
    return valid_ ? dbus_message_iter_get_arg_type(iter_) : DBUS_TYPE_INVALID;
}

std::string DbusArgReader::Signature() const {
    if (!valid_) {
        return std::string();
    }
    char* signature = dbus_message_iter_get_signature(iter_);
    if (signature == nullptr) {
        return std::string();
    }
    std::string copy(signature);
    dbus_free(signature);
    return copy;
}

bool DbusArgReader::ReadString(std::string& value) {
    const char* text = nullptr;
    if (!ReadBasic(DBUS_TYPE_STRING, &text) || text == nullptr) {
        return false;
    }
    value = text;
    return true;
}

bool DbusArgReader::ReadString(std::string& value, std::size_t max_bytes) {
    if (state_.failed) {
        return false;
    }
    const char* text = nullptr;
    if (!ReadBasic(DBUS_TYPE_STRING, &text) || text == nullptr) {
        return false;
    }
    // ReadBasic hands back a pointer into the message, not a copy, so the
    // length is known before anything is allocated for the value. The probe
    // stops one byte past the bound (a bound of SIZE_MAX means any length).
    const std::size_t probe = max_bytes < std::numeric_limits<std::size_t>::max() ? max_bytes + 1
                                                                                 : max_bytes;
    if (::strnlen(text, probe) > max_bytes) {
        return Fail("a string longer than " + std::to_string(max_bytes) + " bytes was refused");
    }
    value = text;
    return true;
}

bool DbusArgReader::ReadObjectPath(std::string& value) {
    const char* text = nullptr;
    if (!ReadBasic(DBUS_TYPE_OBJECT_PATH, &text) || text == nullptr) {
        return false;
    }
    value = text;
    return true;
}

bool DbusArgReader::ReadInt32(std::int32_t& value) {
    dbus_int32_t raw = 0;
    if (!ReadBasic(DBUS_TYPE_INT32, &raw)) {
        return false;
    }
    value = raw;
    return true;
}

bool DbusArgReader::ReadUInt32(std::uint32_t& value) {
    dbus_uint32_t raw = 0;
    if (!ReadBasic(DBUS_TYPE_UINT32, &raw)) {
        return false;
    }
    value = raw;
    return true;
}

bool DbusArgReader::ReadInt64(std::int64_t& value) {
    dbus_int64_t raw = 0;
    if (!ReadBasic(DBUS_TYPE_INT64, &raw)) {
        return false;
    }
    value = raw;
    return true;
}

bool DbusArgReader::ReadBoolean(bool& value) {
    dbus_bool_t raw = FALSE;
    if (!ReadBasic(DBUS_TYPE_BOOLEAN, &raw)) {
        return false;
    }
    value = raw != FALSE;
    return true;
}

bool DbusArgReader::ReadDouble(double& value) {
    return ReadBasic(DBUS_TYPE_DOUBLE, &value);
}

bool DbusArgReader::ReadByte(std::uint8_t& value) {
    unsigned char raw = 0;
    if (!ReadBasic(DBUS_TYPE_BYTE, &raw)) {
        return false;
    }
    value = raw;
    return true;
}

bool DbusArgReader::ReadStringArray(std::vector<std::string>& values) {
    if (state_.failed) {
        return false;
    }
    if (ArgType() != DBUS_TYPE_ARRAY
        || dbus_message_iter_get_element_type(iter_) != DBUS_TYPE_STRING) {
        return Fail("expected an array of strings, not " + TypeName(ArgType()));
    }
    return ReadContainer(DBUS_TYPE_ARRAY, [&values](DbusArgReader& element) {
        while (!element.AtEnd()) {
            std::string value;
            if (!element.ReadString(value)) {
                return;
            }
            values.push_back(std::move(value));
        }
    });
}

bool DbusArgReader::Skip() {
    if (state_.failed) {
        return false;
    }
    if (AtEnd()) {
        return Fail("nothing to skip: the message body ends here");
    }
    Advance();
    return true;
}

bool DbusArgReader::ReadArray(const std::function<void(DbusArgReader&)>& read) {
    if (state_.failed) {
        return false;
    }
    return ReadContainer(DBUS_TYPE_ARRAY, read);
}

bool DbusArgReader::ReadStruct(const std::function<void(DbusArgReader&)>& read) {
    if (state_.failed) {
        return false;
    }
    return ReadContainer(DBUS_TYPE_STRUCT, read);
}

bool DbusArgReader::ReadVariant(const std::function<void(DbusArgReader&)>& read) {
    if (state_.failed) {
        return false;
    }
    return ReadContainer(DBUS_TYPE_VARIANT, read);
}

bool DbusArgReader::ReadDictEntry(const std::function<void(DbusArgReader&)>& read) {
    if (state_.failed) {
        return false;
    }
    return ReadContainer(DBUS_TYPE_DICT_ENTRY, read);
}

bool DbusArgReader::Failed() const {
    return state_.failed;
}

const std::string& DbusArgReader::Error() const {
    return state_.error;
}

bool DbusArgReader::ReadBasic(int type, void* value) {
    if (state_.failed) {
        return false;
    }
    const int actual = ArgType();
    if (actual == DBUS_TYPE_INVALID) {
        return Fail("expected " + TypeName(type) + " but the message body ends here");
    }
    if (actual != type) {
        // libdbus hands back garbage for a mismatched read, so refuse here.
        return Fail("expected " + TypeName(type) + " but got " + TypeName(actual));
    }
    dbus_message_iter_get_basic(iter_, value);
    Advance();
    return true;
}

bool DbusArgReader::ReadContainer(int container_type, const std::function<void(DbusArgReader&)>& read) {
    if (state_.failed) {
        return false;
    }
    const int actual = ArgType();
    if (actual == DBUS_TYPE_INVALID) {
        return Fail("expected " + TypeName(container_type) + " but the message body ends here");
    }
    if (actual != container_type) {
        // Recursing into anything but a container crashes libdbus; this
        // check is what keeps the recurse below safe.
        return Fail("expected " + TypeName(container_type) + " but got " + TypeName(actual));
    }
    DBusMessageIter sub;
    dbus_message_iter_recurse(iter_, &sub);
    DbusArgReader child(state_, &sub);
    read(child);
    if (state_.failed) {
        return false;
    }
    Advance();
    return true;
}

void DbusArgReader::Advance() {
    if (valid_ && !AtEnd()) {
        dbus_message_iter_next(iter_);
    }
}

bool DbusArgReader::Fail(const std::string& what) {
    if (!state_.failed) {
        state_.failed = true;
        state_.error = what;
        Warn(what);
    }
    return false;
}

// ---- Method results -------------------------------------------------------

DbusMethodResult DbusMethodResult::Ok() {
    return DbusMethodResult();
}

DbusMethodResult DbusMethodResult::Error(std::string name, std::string message) {
    DbusMethodResult result;
    result.error_name = std::move(name);
    result.error_message = std::move(message);
    return result;
}

DbusMethodResult DbusMethodResult::InvalidArgs(const std::string& message) {
    return Error(DBUS_ERROR_INVALID_ARGS, message);
}

DbusMethodResult DbusMethodResult::Failed(const std::string& message) {
    return Error(DBUS_ERROR_FAILED, message);
}

// ---- Session-bus connection -----------------------------------------------

SessionBus::~SessionBus() {
    Shutdown();
}

bool SessionBus::Connect(int timeout_ms) {
    if (connection_ != nullptr) {
        return dbus_connection_get_is_connected(connection_) != FALSE;
    }
    if (!EnsureThreading()) {
        return false;
    }
    // DECISION: the address is resolved here and opened with
    // dbus_connection_open_private instead of dbus_bus_get_private, which
    // falls back to X11 autolaunch and execs dbus-launch whenever $DISPLAY
    // is set and no bus exists. A dictation daemon must never start a
    // session bus of its own as a side effect of its D-Bus features.
    const std::string address = ResolveSessionBusAddress();
    if (address.empty()) {
        Warn("no session bus: DBUS_SESSION_BUS_ADDRESS is unset and $XDG_RUNTIME_DIR/bus is not a socket");
        return false;
    }
    DBusError error;
    dbus_error_init(&error);
    DBusConnection* connection = dbus_connection_open_private(address.c_str(), &error);
    if (connection == nullptr) {
        Warn("opening the session bus failed: " + ErrorText(error));
        dbus_error_free(&error);
        return false;
    }
    dbus_error_free(&error);
    // SECURITY: never let a lost bus terminate the process.
    dbus_connection_set_exit_on_disconnect(connection, FALSE);
    // The filter sees every incoming message first; it hands the subscribed
    // broadcast signals to their handlers and passes everything else on.
    if (!dbus_connection_add_filter(connection, &OnAnyMessage, this, nullptr)) {
        Warn("out of memory while installing the message filter");
        dbus_connection_close(connection);
        dbus_connection_unref(connection);
        return false;
    }
    connection_ = connection;
    stop_.store(false);
    try {
        dispatch_thread_ = std::thread([this] { RunDispatch(); });
    } catch (const std::exception& e) {
        Warn("starting the dispatch thread failed: " + std::string(e.what()));
        dbus_connection_close(connection_);
        dbus_connection_unref(connection_);
        connection_ = nullptr;
        return false;
    }
    // DECISION: the Hello is sent through the wrapper's own queue-then-wait
    // path rather than dbus_bus_register. libdbus gives that call a fixed
    // internal timeout and exposes no way to shorten it (measured: 69 s
    // against a bus that accepts and never answers), and it would hold the
    // daemon's main thread for all of it. Nothing here needs the unique name
    // dbus_bus_register would have stored; the dispatch thread has to run
    // first because the handshake is driven by dispatching.
    if (!SayHello(timeout_ms <= 0 ? kConnectTimeoutMs : timeout_ms)) {
        Shutdown();  // nothing was exported or owned: closes the connection
        return false;
    }
    return true;
}

bool SessionBus::SayHello(int timeout_ms) {
    MessagePtr call(dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                 DBUS_INTERFACE_DBUS, "Hello"),
                    dbus_message_unref);
    if (!call) {
        Warn("out of memory while preparing the Hello call");
        return false;
    }
    std::string unique_name;  // the bus's answer; not needed beyond the check
    const DbusCallResult result = SendWithReply(call.release(), timeout_ms,
                                                [&unique_name](DbusArgReader& body) {
                                                    body.ReadString(unique_name);
                                                });
    return result.ok;
}

bool SessionBus::IsConnected() const {
    return connection_ != nullptr && dbus_connection_get_is_connected(connection_) != FALSE;
}

bool SessionBus::RequestName(const std::string& name) {
    if (OnDispatchThread()) {
        Warn("RequestName called from a method handler would deadlock the dispatch thread");
        return false;
    }
    if (!IsConnected()) {
        Warn("cannot request '" + name + "': not connected to the session bus");
        return false;
    }
    if (!IsValidBusName(name) || name[0] == ':') {
        Warn("'" + name + "' is not a well-known bus name that can be requested");
        return false;
    }
    if (!owned_name_.empty() && owned_name_ != name) {
        Warn("already owning '" + owned_name_ + "'; a connection requests one name");
        return false;
    }
    dbus_uint32_t reply = 0;
    const DbusCallResult result =
        CallMethod(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "RequestName",
                   kNameCallTimeoutMs,
                   [&name](DbusArgWriter& args) {
                       args.WriteString(name);
                       args.WriteUInt32(DBUS_NAME_FLAG_DO_NOT_QUEUE);
                   },
                   [&reply](DbusArgReader& body) { body.ReadUInt32(reply); });
    if (!result.ok) {
        return false;  // CallMethod logged the cause
    }
    switch (reply) {
        case DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER:
        case DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER:
            owned_name_ = name;
            return true;
        case DBUS_REQUEST_NAME_REPLY_EXISTS:
            Warn("the bus name '" + name + "' is owned by another connection");
            return false;
        default:
            Warn("RequestName returned an unexpected reply " + std::to_string(reply));
            return false;
    }
}

bool SessionBus::ExportObject(const std::string& path, const std::vector<DbusInterface>& interfaces) {
    if (connection_ == nullptr) {
        Warn("cannot export '" + path + "': not connected to the session bus");
        return false;
    }
    // libdbus aborts on an invalid path, interface or member name.
    if (!IsValidObjectPath(path)) {
        Warn("'" + path + "' is not a valid object path");
        return false;
    }
    ExportedObject object;
    for (const DbusInterface& interface : interfaces) {
        if (!IsValidInterfaceName(interface.name)) {
            Warn("'" + interface.name + "' is not a valid interface name");
            return false;
        }
        if (object.interfaces.count(interface.name) != 0) {
            Warn("interface '" + interface.name + "' is listed twice");
            return false;
        }
        auto& methods = object.interfaces[interface.name];
        for (const auto& method : interface.methods) {
            if (!IsValidMemberName(method.first)) {
                Warn("'" + method.first + "' is not a valid member name");
                return false;
            }
            if (!method.second) {
                Warn("method '" + interface.name + "." + method.first + "' has no handler");
                return false;
            }
            methods.emplace(method.first, method.second);
        }
    }
    std::lock_guard<std::mutex> lock(objects_mutex_);
    if (objects_.count(path) != 0) {
        Warn("'" + path + "' is already exported");
        return false;
    }
    if (!dbus_connection_register_object_path(connection_, path.c_str(), &VTable(), this)) {
        Warn("libdbus refused to register '" + path + "'");
        return false;
    }
    objects_.emplace(path, std::move(object));
    return true;
}

bool SessionBus::UnexportObject(const std::string& path) {
    if (OnDispatchThread()) {
        Warn("UnexportObject called from a method handler would deadlock the dispatch thread");
        return false;
    }
    std::unique_lock<std::mutex> lock(objects_mutex_);
    if (objects_.erase(path) == 0) {
        Warn("'" + path + "' is not exported");
        return false;
    }
    // From here no new lookup finds the object; wait for the running
    // handlers, but only up to the drain deadline. A handler still running
    // past it is left to finish on its own: the dispatch thread keeps every
    // member it could touch alive until Shutdown joins it, and this caller
    // is told (false) that the wait was given up instead of being held.
    const dbus_bool_t unregistered = dbus_connection_unregister_object_path(connection_, path.c_str());
    if (!idle_cv_.wait_for(lock, std::chrono::milliseconds(kHandlerDrainTimeoutMs),
                           [this] { return in_flight_ == 0; })) {
        Warn("a handler of '" + path + "' is still running after " +
             std::to_string(kHandlerDrainTimeoutMs) + " ms; not waiting for it to finish");
        return false;
    }
    if (!unregistered) {
        Warn("libdbus refused to unregister '" + path + "'");
        return false;
    }
    return true;
}

bool SessionBus::EmitSignal(const std::string& path, const std::string& interface,
                            const std::string& member, const DbusArgAppender& append) {
    if (connection_ == nullptr) {
        Warn("cannot emit " + interface + "." + member + ": not connected to the session bus");
        return false;
    }
    // libdbus aborts on an invalid path, interface or member name.
    if (!IsValidObjectPath(path) || !IsValidInterfaceName(interface) || !IsValidMemberName(member)) {
        Warn("cannot emit a signal on '" + path + "', '" + interface + "', '" + member
             + "': invalid name");
        return false;
    }
    // A dead connection still queues the message, hence this check: without
    // it the caller would believe the signal went out.
    if (!IsConnected()) {
        Warn("cannot emit " + interface + "." + member + ": the session bus connection is lost");
        return false;
    }
    MessagePtr signal(dbus_message_new_signal(path.c_str(), interface.c_str(), member.c_str()),
                      dbus_message_unref);
    if (!signal) {
        Warn("out of memory while preparing a signal");
        return false;
    }
    if (append) {
        DbusArgWriter writer(signal.get());
        append(writer);
        if (writer.Failed()) {
            return false;  // the writer logged the cause
        }
    }
    if (!dbus_connection_send(connection_, signal.get(), nullptr)) {
        Warn("out of memory while queueing " + interface + "." + member);
        return false;
    }
    return true;
}

bool SessionBus::InstallMatchRule(const std::string& rule) {
    {
        std::lock_guard<std::mutex> lock(match_mutex_);
        if (match_rules_.count(rule) != 0) {
            return true;  // the bus already holds this rule for this connection
        }
    }
    // DECISION: the AddMatch call goes through CallMethod rather than
    // dbus_bus_add_match: the latter blocks on libdbus's own fixed timeout,
    // the former is bounded by the wrapper's (a hung bus must not hold the
    // caller). The rule itself is what dbus_bus_add_match would have sent.
    const DbusCallResult registered =
        CallMethod(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "AddMatch",
                   kNameCallTimeoutMs, [&rule](DbusArgWriter& args) { args.WriteString(rule); });
    if (!registered.ok) {
        return false;  // CallMethod logged the cause
    }
    std::lock_guard<std::mutex> lock(match_mutex_);
    match_rules_.insert(rule);
    return true;
}

bool SessionBus::AddMatch(const std::string& interface, const std::string& member,
                          const DbusSignalHandler& handler, const std::string& arg0,
                          const std::string& sender) {
    return AddMatchImpl(interface, member, handler, nullptr, arg0, sender);
}

bool SessionBus::AddMatchWithInfo(const std::string& interface, const std::string& member,
                                  const DbusSignalHandlerWithInfo& handler,
                                  const std::string& arg0, const std::string& sender) {
    return AddMatchImpl(interface, member, nullptr, handler, arg0, sender);
}

bool SessionBus::AddMatchImpl(const std::string& interface, const std::string& member,
                              const DbusSignalHandler& handler,
                              const DbusSignalHandlerWithInfo& info_handler,
                              const std::string& arg0, const std::string& sender) {
    const std::string rule = BuildMatchRule(interface, member, arg0, sender);
    if (rule.empty() || (!handler && !info_handler)) {
        Warn("cannot subscribe to " + interface + "." + member + ": invalid name or no handler");
        return false;
    }
    if (connection_ == nullptr) {
        Warn("cannot subscribe to " + interface + "." + member +
             ": not connected to the session bus");
        return false;
    }
    if (!InstallMatchRule(rule)) {
        return false;
    }
    // SECURITY: a well-known sender is followed across owner changes. The
    // bus's own NameOwnerChanged for the name is what keeps the owner record
    // current; the rule is installed before the subscription is recorded, so
    // no change after this point is missed.
    const bool well_known = !sender.empty() && sender[0] != ':' && sender != DBUS_SERVICE_DBUS;
    std::uint64_t changes = 0;
    if (well_known) {
        // The bus's own announcement of every owner change of the name, from
        // the bus itself and for this name only.
        if (!InstallMatchRule(BuildMatchRule(DBUS_INTERFACE_DBUS, "NameOwnerChanged", sender,
                                             DBUS_SERVICE_DBUS))) {
            return false;
        }
        // The record exists from here on, so the filter applies every owner
        // change the bus announces after the rules above.
        std::lock_guard<std::mutex> lock(match_mutex_);
        changes = name_owners_[sender].changes;
    }
    if (!well_known) {
        std::lock_guard<std::mutex> lock(match_mutex_);
        subscriptions_.push_back(Subscription{interface, member, arg0, sender, handler, info_handler});
        return true;
    }
    // The owner as the bus knows it now. NameHasNoOwner is the normal case
    // of a name that does not exist yet; any other failure ends the
    // subscription, because an owner the bus will not name cannot be checked.
    std::string owner;
    const DbusCallResult known =
        CallMethod(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "GetNameOwner",
                   kNameCallTimeoutMs, [&sender](DbusArgWriter& args) { args.WriteString(sender); },
                   [&owner](DbusArgReader& body) { body.ReadString(owner); },
                   /*log_reply_error=*/false);
    const bool no_owner = !known.ok && known.error_name == "org.freedesktop.DBus.Error.NameHasNoOwner";
    const bool valid_owner = known.ok && !owner.empty() && owner[0] == ':' && IsValidBusName(owner);
    if (!no_owner && !valid_owner) {
        Warn("cannot subscribe to " + interface + "." + member + ": the bus did not name the owner of '" +
             sender + "': " + SanitizeBusText(known.ok ? owner : known.error_name));
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(match_mutex_);
        // A change the filter applied meanwhile is newer than this answer.
        if (name_owners_[sender].changes == changes) {
            name_owners_[sender].unique = valid_owner ? owner : std::string();
        }
        subscriptions_.push_back(Subscription{interface, member, arg0, sender, handler, info_handler});
    }
    return true;
}

void SessionBus::FollowNameOwners(DBusMessage* message, const char* sender, const char* arg0) {
    if (arg0 == nullptr || sender == nullptr || std::strcmp(sender, DBUS_SERVICE_DBUS) != 0 ||
        !dbus_message_is_signal(message, DBUS_INTERFACE_DBUS, "NameOwnerChanged")) {
        return;
    }
    const auto tracked = name_owners_.find(arg0);
    if (tracked == name_owners_.end()) {
        return;
    }
    // NameOwnerChanged(name, old owner, new owner): the third argument, an
    // empty string when the name was released. Read through the iterator
    // directly - a reader would log a Warning per malformed signal, which a
    // bus that forges them could turn into a log flood.
    DBusMessageIter body;
    if (!dbus_message_iter_init(message, &body)) {
        return;
    }
    for (int step = 0; step < 2; ++step) {
        if (!dbus_message_iter_next(&body)) {
            return;
        }
    }
    const char* new_owner = nullptr;
    if (dbus_message_iter_get_arg_type(&body) != DBUS_TYPE_STRING) {
        return;
    }
    dbus_message_iter_get_basic(&body, &new_owner);
    if (new_owner == nullptr || (*new_owner != '\0' && !IsValidBusName(new_owner))) {
        return;
    }
    tracked->second.unique = new_owner;
    ++tracked->second.changes;
}

DBusHandlerResult SessionBus::OnAnyMessage(DBusConnection*, DBusMessage* message, void* user_data) {
    return static_cast<SessionBus*>(user_data)->RouteSignal(message);
}

DBusHandlerResult SessionBus::RouteSignal(DBusMessage* message) {
    if (dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_SIGNAL) {
        // Calls and replies are not the filter's: the object tree and the
        // pending calls take them.
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    // The first body argument, when the signal has one as a string.
    const char* arg0 = nullptr;
    DBusMessageIter body;
    if (dbus_message_iter_init(message, &body) &&
        dbus_message_iter_get_arg_type(&body) == DBUS_TYPE_STRING) {
        dbus_message_iter_get_basic(&body, &arg0);
    }
    const char* sender = dbus_message_get_sender(message);
    const std::string sender_text = sender != nullptr ? sender : "";
    std::vector<DbusSignalHandler> handlers;
    std::vector<DbusSignalHandlerWithInfo> info_handlers;
    bool wrong_sender = false;
    {
        std::lock_guard<std::mutex> lock(match_mutex_);
        FollowNameOwners(message, sender, arg0);
        for (const Subscription& subscription : subscriptions_) {
            if (dbus_message_is_signal(message, subscription.interface.c_str(),
                                       subscription.member.c_str()) &&
                (subscription.arg0.empty() ||
                 (arg0 != nullptr && subscription.arg0 == arg0))) {
                std::string owner;
                if (!subscription.sender.empty() && subscription.sender[0] != ':' &&
                    subscription.sender != DBUS_SERVICE_DBUS) {
                    const auto tracked = name_owners_.find(subscription.sender);
                    owner = tracked != name_owners_.end() ? tracked->second.unique : std::string();
                }
                if (SignalSenderMatches(subscription.sender, sender_text, owner)) {
                    if (subscription.handler) {
                        handlers.push_back(subscription.handler);
                    }
                    if (subscription.info_handler) {
                        info_handlers.push_back(subscription.info_handler);
                    }
                } else {
                    wrong_sender = true;
                }
            }
        }
    }
    if (handlers.empty() && info_handlers.empty()) {
        // A signal the bus matched although another connection sent it: the
        // rule was bypassed. Logged once per connection, never per signal.
        if (wrong_sender && !sender_drop_logged_.exchange(true)) {
            Warn("a signal matched a subscription but came from another sender; ignored (" +
                 std::string(dbus_message_get_interface(message) != nullptr
                                 ? dbus_message_get_interface(message)
                                 : "") +
                 "." +
                 std::string(dbus_message_get_member(message) != nullptr
                                 ? dbus_message_get_member(message)
                                 : "") +
                 ")");
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    for (const DbusSignalHandler& handler : handlers) {
        // Exceptions must not unwind through libdbus's C frames.
        try {
            DbusArgReader args(message);
            handler(args);
        } catch (const std::exception& e) {
            Warn("a signal handler threw: " + std::string(e.what()));
        } catch (...) {
            Warn("a signal handler threw a non-standard exception");
        }
    }
    const char* signal_path = dbus_message_get_path(message);
    const DbusSignalInfo info{signal_path != nullptr ? signal_path : "", sender_text};
    for (const DbusSignalHandlerWithInfo& handler : info_handlers) {
        // The same exception boundary as above: never unwind through libdbus.
        try {
            DbusArgReader args(message);
            handler(info, args);
        } catch (const std::exception& e) {
            Warn("a signal handler threw: " + std::string(e.what()));
        } catch (...) {
            Warn("a signal handler threw a non-standard exception");
        }
    }
    return DBUS_HANDLER_RESULT_HANDLED;
}

DbusCallResult SessionBus::CallMethod(const std::string& destination, const std::string& path,
                                      const std::string& interface, const std::string& member,
                                      int timeout_ms, const DbusArgAppender& append,
                                      const DbusReplyReader& read_reply, bool log_reply_error) {
    DbusCallResult result;
    if (OnDispatchThread()) {
        result.error_name = DBUS_ERROR_FAILED;
        result.error_message = "CallMethod called from a method handler would deadlock the dispatch thread";
        Warn(result.error_message);
        return result;
    }
    if (!IsConnected()) {
        result.error_name = DBUS_ERROR_DISCONNECTED;
        result.error_message = "not connected to the session bus";
        Warn("cannot call " + member + ": " + result.error_message);
        return result;
    }
    // libdbus aborts on an invalid bus name, path, interface or member name.
    if (!IsValidBusName(destination) || !IsValidObjectPath(path) || !IsValidInterfaceName(interface)
        || !IsValidMemberName(member)) {
        result.error_name = DBUS_ERROR_INVALID_ARGS;
        result.error_message = "invalid destination, path, interface or member name";
        Warn(result.error_message + " for " + destination + " " + path + " " + interface + "."
             + member);
        return result;
    }
    MessagePtr call(dbus_message_new_method_call(destination.c_str(), path.c_str(),
                                                 interface.c_str(), member.c_str()),
                    dbus_message_unref);
    if (!call) {
        result.error_name = DBUS_ERROR_NO_MEMORY;
        result.error_message = "out of memory while preparing the call";
        Warn(result.error_message);
        return result;
    }
    if (append) {
        DbusArgWriter writer(call.get());
        append(writer);
        if (writer.Failed()) {
            result.error_name = DBUS_ERROR_INVALID_ARGS;
            result.error_message = "the arguments could not be encoded: " + writer.Error();
            return result;  // the writer logged the cause
        }
    }
    return SendWithReply(call.release(), timeout_ms <= 0 ? kDefaultCallTimeoutMs : timeout_ms,
                         read_reply, log_reply_error);
}

void SessionBus::Shutdown() {
    if (OnDispatchThread()) {
        Warn("Shutdown called from a method handler would deadlock the dispatch thread");
        return;
    }
    // Order matters: the name is released while the dispatch thread still
    // completes calls, the thread is joined before anything it could touch
    // is torn down, and no handler can be running once this returns.
    if (connection_ != nullptr && !owned_name_.empty()
        && dbus_connection_get_is_connected(connection_) != FALSE) {
        if (!ReleaseName(owned_name_)) {
            Warn("releasing '" + owned_name_ + "' failed");
        }
    }
    owned_name_.clear();
    stop_.store(true);
    if (dispatch_thread_.joinable()) {
        dispatch_thread_.join();
    }
    {
        std::lock_guard<std::mutex> lock(objects_mutex_);
        for (const auto& object : objects_) {
            dbus_connection_unregister_object_path(connection_, object.first.c_str());
        }
        objects_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(match_mutex_);
        subscriptions_.clear();  // the dispatch thread is joined: no handler is running
        name_owners_.clear();
        match_rules_.clear();
    }
    sender_drop_logged_.store(false);
    if (connection_ != nullptr) {
        dbus_connection_close(connection_);
        dbus_connection_unref(connection_);
        connection_ = nullptr;
    }
}

DBusHandlerResult SessionBus::OnMessage(DBusConnection*, DBusMessage* message, void* user_data) {
    return static_cast<SessionBus*>(user_data)->Dispatch(message);
}

const DBusObjectPathVTable& SessionBus::VTable() {
    static const DBusObjectPathVTable table = {
        nullptr, &SessionBus::OnMessage, nullptr, nullptr, nullptr, nullptr,
    };
    return table;
}

DBusHandlerResult SessionBus::Dispatch(DBusMessage* message) {
    // Only method calls are routed to objects; signals and replies are not
    // addressed to a path.
    if (dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_METHOD_CALL) {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    const char* path = dbus_message_get_path(message);
    const char* interface = dbus_message_get_interface(message);
    const char* member = dbus_message_get_member(message);
    const std::string what = std::string(member != nullptr ? member : "") + " on "
                           + (interface != nullptr ? interface : "(no interface)");
    DbusMethodHandler handler;
    bool interface_exported = false;
    {
        std::lock_guard<std::mutex> lock(objects_mutex_);
        const auto object = objects_.find(path != nullptr ? path : "");
        if (object != objects_.end() && interface != nullptr) {
            const auto it = object->second.interfaces.find(interface);
            if (it != object->second.interfaces.end()) {
                interface_exported = true;
                if (member != nullptr) {
                    const auto method = it->second.find(member);
                    if (method != it->second.end()) {
                        // The copy keeps the callable alive after the lock;
                        // the count lets UnexportObject wait for this run.
                        handler = method->second;
                        ++in_flight_;
                    }
                }
            }
        }
    }
    if (!handler) {
        if (interface != nullptr && std::strcmp(interface, DBUS_INTERFACE_PEER) == 0) {
            AnswerPeer(message, member);
        } else if (interface == nullptr || member == nullptr) {
            ReplyWithError(message, DBUS_ERROR_UNKNOWN_METHOD,
                           "Method call without an interface or a member");
        } else if (interface_exported) {
            ReplyWithError(message, DBUS_ERROR_UNKNOWN_METHOD,
                           "Method \"" + std::string(member) + "\" with signature \""
                               + dbus_message_get_signature(message) + "\" on interface \""
                               + interface + "\" doesn't exist");
        } else {
            ReplyWithError(message, DBUS_ERROR_UNKNOWN_INTERFACE,
                           "Interface \"" + std::string(interface) + "\" on object \""
                               + (path != nullptr ? path : "") + "\" doesn't exist");
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    MessagePtr reply(dbus_message_new_method_return(message), dbus_message_unref);
    if (!reply) {
        Warn("out of memory while preparing a reply; the call to " + what + " is dropped");
        FinishHandler();
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    DbusMethodResult result = DbusMethodResult::Ok();
    // Exceptions must not unwind through libdbus's C frames.
    try {
        DbusArgReader args(message);
        DbusArgWriter writer(reply.get());
        result = handler(args, writer);
        if (!result.IsError() && writer.Failed()) {
            result = DbusMethodResult::Failed("the reply could not be encoded: " + writer.Error());
        }
    } catch (const std::exception& e) {
        Warn("a handler of " + what + " threw: " + e.what());
        result = DbusMethodResult::Failed("the method handler threw an exception");
    } catch (...) {
        Warn("a handler of " + what + " threw a non-standard exception");
        result = DbusMethodResult::Failed("the method handler threw an exception");
    }
    if (!dbus_message_get_no_reply(message)) {
        if (result.IsError()) {
            ReplyWithError(message, result.error_name, result.error_message);
        } else if (!SendReply(reply.get())) {
            Warn("queueing the reply to " + what + " failed");
        }
    }
    FinishHandler();
    return DBUS_HANDLER_RESULT_HANDLED;
}

void SessionBus::AnswerPeer(DBusMessage* call, const char* member) {
    // Every D-Bus object answers org.freedesktop.DBus.Peer. Current libdbus
    // does so before consulting the object; this is the fallback for
    // libraries that do not, so Ping never comes back as UnknownMethod.
    if (member == nullptr) {
        ReplyWithError(call, DBUS_ERROR_UNKNOWN_METHOD,
                       std::string("Method call without a member on ") + DBUS_INTERFACE_PEER);
        return;
    }
    if (std::strcmp(member, "Ping") == 0) {
        MessagePtr reply(dbus_message_new_method_return(call), dbus_message_unref);
        if (!reply) {
            Warn("out of memory while preparing a reply to Ping");
            return;
        }
        SendOrLog(call, reply.get());
        return;
    }
    if (std::strcmp(member, "GetMachineId") == 0) {
        MessagePtr reply(dbus_message_new_method_return(call), dbus_message_unref);
        char* id = reply ? dbus_get_local_machine_id() : nullptr;
        if (id != nullptr) {
            DbusArgWriter writer(reply.get());
            writer.WriteString(id);
            dbus_free(id);
            if (!writer.Failed()) {
                SendOrLog(call, reply.get());
                return;
            }
        }
        ReplyWithError(call, DBUS_ERROR_NO_MEMORY, "the machine id is not available");
        return;
    }
    ReplyWithError(call, DBUS_ERROR_UNKNOWN_METHOD,
                   std::string("Method \"") + member + "\" on interface \"" + DBUS_INTERFACE_PEER
                       + "\" doesn't exist");
}

void SessionBus::ReplyWithError(DBusMessage* call, const std::string& name,
                                const std::string& message) {
    if (dbus_message_get_no_reply(call)) {
        return;
    }
    // libdbus aborts on an invalid error name or a non-UTF-8 message.
    std::string safe_name = name;
    if (!IsValidInterfaceName(name)) {
        Warn("'" + name + "' is not a valid error name; using " + DBUS_ERROR_FAILED);
        safe_name = DBUS_ERROR_FAILED;
    }
    std::string safe_message = message;
    if (!IsUsableText(message)) {
        Warn("an error message was not valid UTF-8; it was replaced");
        safe_message = "the error message was not valid UTF-8";
    }
    MessagePtr reply(dbus_message_new_error(call, safe_name.c_str(), safe_message.c_str()),
                     dbus_message_unref);
    if (!reply) {
        Warn("out of memory while preparing an error reply");
        return;
    }
    SendOrLog(call, reply.get());
}

void SessionBus::SendOrLog(DBusMessage* call, DBusMessage* reply) {
    if (dbus_message_get_no_reply(call)) {
        return;
    }
    if (!SendReply(reply)) {
        Warn("queueing a reply failed");
    }
}

void SessionBus::FinishHandler() {
    {
        std::lock_guard<std::mutex> lock(objects_mutex_);
        --in_flight_;
    }
    idle_cv_.notify_all();
}

void SessionBus::RunDispatch() {
    dispatch_id_.store(std::this_thread::get_id());
    while (!stop_.load()) {
        if (!dbus_connection_read_write_dispatch(connection_, kDispatchTimeoutMs)) {
            // FALSE means the connection is gone (or out of memory) and the
            // call keeps returning FALSE, so the loop ends here instead of
            // spinning. The connection stays valid until Shutdown.
            Warn("the session bus connection was lost");
            break;
        }
    }
    dispatch_id_.store(std::thread::id());
}

bool SessionBus::OnDispatchThread() const {
    return std::this_thread::get_id() == dispatch_id_.load();
}

bool SessionBus::SendReply(DBusMessage* reply) {
    // Queued here on the dispatch thread; the next dispatch iteration writes
    // it out, so a slow bus never blocks a handler.
    return dbus_connection_send(connection_, reply, nullptr) != FALSE;
}

DbusCallResult SessionBus::SendWithReply(DBusMessage* call, int timeout_ms,
                                         const DbusReplyReader& read_reply, bool log_reply_error) {
    MessagePtr owner(call, dbus_message_unref);
    DbusCallResult result;
    const char* member = dbus_message_get_member(call);
    const char* destination = dbus_message_get_destination(call);
    const std::string what = std::string(member != nullptr ? member : "") + " on "
                           + (destination != nullptr ? destination : "");
    // DECISION: the call is queued without blocking and the dispatch thread
    // completes it (a reply is matched to its call while a connection is
    // dispatched). Blocking inside libdbus on this thread instead fights the
    // dispatch thread for the connection: measured at several seconds per
    // call, growing with each one. The timeout is enforced here because
    // libdbus only expires pending calls from a main loop this wrapper does
    // not run.
    DBusPendingCall* pending = nullptr;
    if (!dbus_connection_send_with_reply(connection_, call, &pending, DBUS_TIMEOUT_INFINITE)) {
        result.error_name = DBUS_ERROR_NO_MEMORY;
        result.error_message = "out of memory while queueing the call";
        Warn("calling " + what + " failed: " + result.error_message);
        return result;
    }
    if (pending == nullptr) {
        result.error_name = DBUS_ERROR_NO_REPLY;
        result.error_message = "the call does not expect a reply";
        Warn("calling " + what + " failed: " + result.error_message);
        return result;
    }
    auto wait = std::make_shared<PendingWait>();
    auto* box = new std::shared_ptr<PendingWait>(wait);
    if (!dbus_pending_call_set_notify(pending, &OnPendingCallCompleted, box, &FreePendingWaitBox)) {
        delete box;
        dbus_pending_call_unref(pending);
        result.error_name = DBUS_ERROR_NO_MEMORY;
        result.error_message = "out of memory while watching the call";
        Warn("calling " + what + " failed: " + result.error_message);
        return result;
    }
    {
        std::unique_lock<std::mutex> lock(wait->mutex);
        if (!wait->changed.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                    [&wait] { return wait->done; })) {
            // Give up; a reply that still arrives is dropped by libdbus.
            dbus_pending_call_cancel(pending);
        }
    }
    const bool completed = dbus_pending_call_get_completed(pending) != FALSE;
    DBusMessage* raw_reply = completed ? dbus_pending_call_steal_reply(pending) : nullptr;
    // Also frees the box through its free function once libdbus is done.
    dbus_pending_call_unref(pending);
    if (raw_reply == nullptr) {
        result.error_name = DBUS_ERROR_NO_REPLY;
        result.error_message = "no reply within " + std::to_string(timeout_ms) + " ms";
        Warn("calling " + what + " failed: " + result.error_name + ": " + result.error_message);
        return result;
    }
    MessagePtr reply(raw_reply, dbus_message_unref);
    if (dbus_message_get_type(raw_reply) == DBUS_MESSAGE_TYPE_ERROR) {
        const char* error_name = dbus_message_get_error_name(raw_reply);
        result.error_name = error_name != nullptr ? error_name : DBUS_ERROR_FAILED;
        DbusArgReader body(raw_reply);
        if (!body.ReadString(result.error_message) || result.error_message.empty()) {
            result.error_message = "the peer returned an error without a message";
        }
        // Both strings come from the peer: sanitised here so a message with
        // newlines cannot forge log lines. The caller gets them unchanged.
        if (log_reply_error) {
            Warn(what + " returned an error: " + SanitizeBusText(result.error_name) + ": " +
                 SanitizeBusText(result.error_message));
        }
        return result;
    }
    if (read_reply) {
        DbusArgReader body(raw_reply);
        read_reply(body);
        if (body.Failed()) {
            result.error_name = DBUS_ERROR_INVALID_ARGS;
            result.error_message = "the reply could not be read: " + body.Error();
            return result;  // the reader logged the cause
        }
    }
    result.ok = true;
    return result;
}

bool SessionBus::ReleaseName(const std::string& name) {
    dbus_uint32_t reply = 0;
    const DbusCallResult result =
        CallMethod(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "ReleaseName",
                   kNameCallTimeoutMs, [&name](DbusArgWriter& args) { args.WriteString(name); },
                   [&reply](DbusArgReader& body) { body.ReadUInt32(reply); });
    return result.ok && reply == DBUS_RELEASE_NAME_REPLY_RELEASED;
}

}  // namespace lwf::dbus
