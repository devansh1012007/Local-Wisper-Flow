#include "os/LinuxHotkeyPortal.h"

#include "core/Log.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

#if defined(LWF_HAVE_SDBUS)
#include <systemd/sd-bus.h>
#include <unistd.h>
#endif

namespace lwf::linuxportal {
namespace {

std::int64_t NowMonotonicMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string KeyNameForXdgTrigger(std::uint32_t vk) {
    switch (vk) {
        case HotkeyBinding::kCtrl:
            return "CTRL";
        case HotkeyBinding::kShift:
            return "SHIFT";
        case HotkeyBinding::kAlt:
        case HotkeyBinding::kLeftAlt:
            return "ALT";
        case HotkeyBinding::kRightAlt:
            return "Alt_R";
        case HotkeyBinding::kWin:
            return "LOGO";
        case HotkeyBinding::kEscape:
            return "Escape";
        case HotkeyBinding::kSpace:
            return "space";
        case HotkeyBinding::kTab:
            return "Tab";
        case HotkeyBinding::kInsert:
            return "Insert";
        case HotkeyBinding::kCapsLock:
            return "Caps_Lock";
        case HotkeyBinding::kScrollLock:
            return "Scroll_Lock";
        case HotkeyBinding::kPause:
            return "Pause";
        default:
            break;
    }
    if (vk >= HotkeyBinding::kF1 && vk < HotkeyBinding::kF1 + 12) {
        return "F" + std::to_string(1 + (vk - HotkeyBinding::kF1));
    }
    if (vk >= static_cast<std::uint32_t>('A') && vk <= static_cast<std::uint32_t>('Z')) {
        return std::string(1, static_cast<char>(std::tolower(static_cast<unsigned char>(vk))));
    }
    if (vk >= static_cast<std::uint32_t>('0') && vk <= static_cast<std::uint32_t>('9')) {
        return std::string(1, static_cast<char>(vk));
    }
    return {};
}

EngineEvent MakeEngineEvent(EngineEventType type, std::int64_t timestamp_ms) {
    EngineEvent ev;
    ev.type = type;
    ev.timestamp_ms = timestamp_ms;
    return ev;
}

}  // namespace

const char* ShortcutIdForRole(BindingRole role) {
    switch (role) {
        case BindingRole::PushToTalk:
            return "ptt";
        case BindingRole::HandsFreeToggle:
            return "toggle";
        case BindingRole::Cancel:
            return "cancel";
        case BindingRole::CommandMode:
            return "command";
        case BindingRole::PasteLast:
            return "paste-last";
    }
    return "ptt";
}

std::optional<BindingRole> RoleFromShortcutId(const std::string& id) {
    if (id == "ptt") {
        return BindingRole::PushToTalk;
    }
    if (id == "toggle") {
        return BindingRole::HandsFreeToggle;
    }
    if (id == "cancel") {
        return BindingRole::Cancel;
    }
    if (id == "command") {
        return BindingRole::CommandMode;
    }
    if (id == "paste-last") {
        return BindingRole::PasteLast;
    }
    return std::nullopt;
}

const char* DescriptionForRole(BindingRole role) {
    switch (role) {
        case BindingRole::PushToTalk:
            return "Push to talk (hold)";
        case BindingRole::HandsFreeToggle:
            return "Toggle hands-free dictation";
        case BindingRole::Cancel:
            return "Cancel active dictation";
        case BindingRole::CommandMode:
            return "Command mode";
        case BindingRole::PasteLast:
            return "Paste last transcript";
    }
    return "Dictation shortcut";
}

std::string BuildPreferredTrigger(const Binding& binding) {
    if (binding.keys.empty()) {
        return {};
    }
    std::string out;
    for (std::uint32_t vk : binding.keys) {
        const std::string key = KeyNameForXdgTrigger(vk);
        if (key.empty()) {
            return {};
        }
        if (!out.empty()) {
            out.push_back('+');
        }
        out += key;
    }
    return out;
}

std::vector<PortalShortcutSpec> BuildShortcutSpecs(const std::vector<Binding>& bindings) {
    std::vector<PortalShortcutSpec> specs;
    std::set<std::string> seen_ids;
    for (const Binding& binding : bindings) {
        const std::string id = ShortcutIdForRole(binding.role);
        if (!seen_ids.insert(id).second) {
            continue;
        }
        PortalShortcutSpec spec;
        spec.id = id;
        spec.description = DescriptionForRole(binding.role);
        spec.preferred_trigger = BuildPreferredTrigger(binding);
        specs.push_back(std::move(spec));
    }
    return specs;
}

std::string SanitizeToken(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char ch : raw) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) || ch == '_') {
            out.push_back(ch);
        }
    }
    return out;
}

std::string PortalRequestPath(const std::string& unique_sender, const std::string& token) {
    const std::string clean_token = SanitizeToken(token);
    if (unique_sender.empty() || clean_token.empty()) {
        return {};
    }
    std::string sender = unique_sender;
    if (!sender.empty() && sender.front() == ':') {
        sender.erase(sender.begin());
    }
    std::replace(sender.begin(), sender.end(), '.', '_');
    sender = SanitizeToken(sender);
    if (sender.empty()) {
        return {};
    }
    return std::string(kPortalObjectPath) + "/request/" + sender + "/" + clean_token;
}

std::optional<std::uint32_t> ParsePortalVersionText(const std::string& text) {
    std::size_t pos = text.find_first_of("0123456789");
    if (pos == std::string::npos) {
        return std::nullopt;
    }
    // Skip the width suffix in "uint32 N" variants.
    const std::size_t uint_pos = text.find("uint32");
    if (uint_pos != std::string::npos) {
        pos = text.find_first_of("0123456789", uint_pos + 6);
        if (pos == std::string::npos) {
            return std::nullopt;
        }
    }
    std::uint64_t value = 0;
    std::size_t digits = 0;
    while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) {
        value = value * 10 + static_cast<std::uint64_t>(text[pos] - '0');
        if (value > 0xFFFFFFFFULL) {
            return std::nullopt;
        }
        ++pos;
        ++digits;
    }
    if (digits == 0) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(value);
}

void PortalShortcutState::Reset() {
    phase_ = Phase::Idle;
    session_handle_.clear();
    last_error_.clear();
    cancel_armed_ = false;
    ptt_held_ = false;
}

void PortalShortcutState::BeginProbe() {
    phase_ = Phase::Probing;
    session_handle_.clear();
    last_error_.clear();
    ptt_held_ = false;
}

bool PortalShortcutState::OnVersionResult(std::uint32_t version) {
    if (phase_ == Phase::Failed || phase_ == Phase::Stopped) {
        return false;
    }
    if (version < kMinPortalVersion) {
        phase_ = Phase::Failed;
        last_error_ = "GlobalShortcuts portal version is unsupported";
        return false;
    }
    phase_ = Phase::CreatingSession;
    return true;
}

bool PortalShortcutState::OnCreateSessionResponse(std::uint32_t response,
                                                  const std::string& session_handle) {
    if (phase_ == Phase::Failed || phase_ == Phase::Stopped) {
        return false;
    }
    if (response != 0) {
        phase_ = Phase::Failed;
        last_error_ = "portal CreateSession rejected (response=" + std::to_string(response) + ")";
        return false;
    }
    if (session_handle.empty()) {
        phase_ = Phase::Failed;
        last_error_ = "portal CreateSession returned empty session_handle";
        return false;
    }
    session_handle_ = session_handle;
    phase_ = Phase::BindingShortcuts;
    return true;
}

bool PortalShortcutState::OnBindShortcutsResponse(std::uint32_t response) {
    if (phase_ == Phase::Failed || phase_ == Phase::Stopped) {
        return false;
    }
    if (response != 0) {
        phase_ = Phase::Failed;
        last_error_ = "portal BindShortcuts rejected (response=" + std::to_string(response) + ")";
        return false;
    }
    phase_ = Phase::Active;
    return true;
}

std::optional<EngineEvent> PortalShortcutState::OnShortcutSignal(const std::string& shortcut_id,
                                                                 bool activated,
                                                                 std::int64_t timestamp_ms) {
    if (phase_ != Phase::Active) {
        return std::nullopt;
    }
    const std::optional<BindingRole> role = RoleFromShortcutId(shortcut_id);
    if (!role.has_value()) {
        return std::nullopt;
    }
    switch (*role) {
        case BindingRole::PushToTalk:
            if (activated) {
                if (ptt_held_) {
                    return std::nullopt;
                }
                ptt_held_ = true;
                return MakeEngineEvent(EngineEventType::PttPress, timestamp_ms);
            }
            if (!ptt_held_) {
                return std::nullopt;
            }
            ptt_held_ = false;
            return MakeEngineEvent(EngineEventType::PttRelease, timestamp_ms);
        case BindingRole::HandsFreeToggle:
            return activated ? std::optional<EngineEvent>(
                                   MakeEngineEvent(EngineEventType::Toggle, timestamp_ms))
                             : std::nullopt;
        case BindingRole::Cancel:
            if (!activated || !cancel_armed_) {
                return std::nullopt;
            }
            return MakeEngineEvent(EngineEventType::Cancel, timestamp_ms);
        case BindingRole::CommandMode:
            return activated ? std::optional<EngineEvent>(
                                   MakeEngineEvent(EngineEventType::CommandMode, timestamp_ms))
                             : std::nullopt;
        case BindingRole::PasteLast:
            return activated ? std::optional<EngineEvent>(
                                   MakeEngineEvent(EngineEventType::PasteLast, timestamp_ms))
                             : std::nullopt;
    }
    return std::nullopt;
}

std::optional<EngineEvent> PortalShortcutState::OnSessionClosed(std::int64_t timestamp_ms) {
    const bool was_held = ptt_held_;
    ptt_held_ = false;
    if (phase_ != Phase::Stopped) {
        phase_ = Phase::Failed;
        last_error_ = "portal session closed by desktop";
    }
    if (was_held) {
        return MakeEngineEvent(EngineEventType::PttRelease, timestamp_ms);
    }
    return std::nullopt;
}

std::optional<EngineEvent> PortalShortcutState::Stop(std::int64_t timestamp_ms) {
    const bool was_held = ptt_held_;
    ptt_held_ = false;
    phase_ = Phase::Stopped;
    if (was_held) {
        return MakeEngineEvent(EngineEventType::PttRelease, timestamp_ms);
    }
    return std::nullopt;
}

void PortalShortcutState::SetCancelArmed(bool armed) {
    cancel_armed_ = armed;
}

#if defined(LWF_HAVE_SDBUS)

namespace {

constexpr std::uint64_t kMethodTimeoutUsec = 5ULL * 1000ULL * 1000ULL;
constexpr int kResponseTimeoutMs = 15000;

struct ResponseWaiter {
    bool done = false;
    std::uint32_t code = 2;
    std::string session_handle;
};

int OnPortalResponse(sd_bus_message* msg, void* userdata, sd_bus_error*) {
    auto* waiter = static_cast<ResponseWaiter*>(userdata);
    std::uint32_t code = 2;
    if (sd_bus_message_read(msg, "u", &code) < 0) {
        waiter->done = true;
        waiter->code = 2;
        return 0;
    }
    waiter->code = code;
    if (sd_bus_message_enter_container(msg, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(msg, 'e', "sv") > 0) {
            const char* key = nullptr;
            if (sd_bus_message_read(msg, "s", &key) < 0) {
                sd_bus_message_exit_container(msg);
                break;
            }
            if (key != nullptr && std::string(key) == "session_handle") {
                const char* handle = nullptr;
                if (sd_bus_message_read(msg, "v", "s", &handle) >= 0 && handle != nullptr) {
                    waiter->session_handle = handle;
                } else {
                    sd_bus_message_skip(msg, "v");
                }
            } else {
                sd_bus_message_skip(msg, "v");
            }
            sd_bus_message_exit_container(msg);
        }
        sd_bus_message_exit_container(msg);
    }
    waiter->done = true;
    return 0;
}

class NativeSdBusPortalBackend final : public IPortalBackend {
public:
    ~NativeSdBusPortalBackend() override { Stop(); }

    bool IsAvailable() override {
        sd_bus* bus = nullptr;
        if (sd_bus_open_user(&bus) < 0 || bus == nullptr) {
            return false;
        }
        sd_bus_error error = SD_BUS_ERROR_NULL;
        std::uint32_t version = 0;
        const int rc = sd_bus_get_property_trivial(bus, kPortalBusName, kPortalObjectPath,
                                                   kPortalGlobalShortcutsIface, "version", &error,
                                                   'u', &version);
        sd_bus_error_free(&error);
        sd_bus_flush_close_unref(bus);
        return rc >= 0 && version >= kMinPortalVersion;
    }

    bool Start(const std::vector<PortalShortcutSpec>& shortcuts,
               Callbacks callbacks,
               std::string& session_handle_out,
               std::string& error_out) override {
        Stop();
        if (shortcuts.empty()) {
            error_out = "no shortcuts configured for GlobalShortcuts portal";
            return false;
        }
        if (sd_bus_open_user(&bus_) < 0 || bus_ == nullptr) {
            error_out = "failed to connect to session D-Bus";
            return false;
        }

        const char* unique_name = nullptr;
        if (sd_bus_get_unique_name(bus_, &unique_name) < 0 || unique_name == nullptr) {
            error_out = "failed to obtain D-Bus unique sender name";
            CleanupBus();
            return false;
        }

        sd_bus_error error = SD_BUS_ERROR_NULL;
        std::uint32_t version = 0;
        const int ver_rc = sd_bus_get_property_trivial(
            bus_, kPortalBusName, kPortalObjectPath, kPortalGlobalShortcutsIface, "version",
            &error, 'u', &version);
        if (ver_rc < 0 || version < kMinPortalVersion) {
            error_out = error.message != nullptr
                            ? std::string("GlobalShortcuts portal unavailable: ") + error.message
                            : "GlobalShortcuts portal unavailable";
            sd_bus_error_free(&error);
            CleanupBus();
            return false;
        }
        sd_bus_error_free(&error);

        const std::string token_base =
            SanitizeToken("lwf_" + std::to_string(static_cast<unsigned long>(::getpid())) + "_" +
                          std::to_string(++token_counter_));
        const std::string create_token = token_base + "_create";
        const std::string session_token = token_base + "_session";
        const std::string create_req_path = PortalRequestPath(unique_name, create_token);
        if (create_req_path.empty()) {
            error_out = "failed to construct portal CreateSession request path";
            CleanupBus();
            return false;
        }

        ResponseWaiter create_waiter;
        sd_bus_slot* req_slot = nullptr;
        if (sd_bus_match_signal(bus_, &req_slot, kPortalBusName, create_req_path.c_str(),
                                kPortalRequestIface, "Response", OnPortalResponse,
                                &create_waiter) < 0) {
            error_out = "failed to subscribe to portal CreateSession Response";
            CleanupBus();
            return false;
        }

        sd_bus_message* msg = nullptr;
        int rc = sd_bus_message_new_method_call(bus_, &msg, kPortalBusName, kPortalObjectPath,
                                                kPortalGlobalShortcutsIface, "CreateSession");
        if (rc >= 0) {
            rc = sd_bus_message_open_container(msg, 'a', "{sv}");
        }
        if (rc >= 0) {
            rc = sd_bus_message_append(msg, "{sv}", "handle_token", "s", create_token.c_str());
        }
        if (rc >= 0) {
            rc = sd_bus_message_append(msg, "{sv}", "session_handle_token", "s",
                                       session_token.c_str());
        }
        if (rc >= 0) {
            rc = sd_bus_message_close_container(msg);
        }
        sd_bus_message* reply = nullptr;
        if (rc >= 0) {
            rc = sd_bus_call(bus_, msg, kMethodTimeoutUsec, &error, &reply);
        }
        sd_bus_message_unref(msg);
        if (reply != nullptr) {
            sd_bus_message_unref(reply);
        }
        if (rc < 0) {
            error_out = error.message != nullptr
                            ? std::string("CreateSession failed: ") + error.message
                            : "CreateSession D-Bus call failed";
            sd_bus_error_free(&error);
            sd_bus_slot_unref(req_slot);
            CleanupBus();
            return false;
        }
        sd_bus_error_free(&error);

        WaitForResponse(create_waiter, kResponseTimeoutMs);
        sd_bus_slot_unref(req_slot);
        if (!create_waiter.done || create_waiter.code != 0 ||
            create_waiter.session_handle.empty()) {
            error_out = "portal CreateSession did not succeed (code=" +
                        std::to_string(create_waiter.code) + ")";
            CleanupBus();
            return false;
        }

        session_handle_ = create_waiter.session_handle;
        callbacks_ = std::move(callbacks);

        if (sd_bus_match_signal(bus_, &activated_slot_, kPortalBusName, kPortalObjectPath,
                                kPortalGlobalShortcutsIface, "Activated", &OnActivatedSignal,
                                this) < 0 ||
            sd_bus_match_signal(bus_, &deactivated_slot_, kPortalBusName, kPortalObjectPath,
                                kPortalGlobalShortcutsIface, "Deactivated", &OnDeactivatedSignal,
                                this) < 0 ||
            sd_bus_match_signal(bus_, &closed_slot_, kPortalBusName, session_handle_.c_str(),
                                kPortalSessionIface, "Closed", &OnSessionClosedSignal, this) < 0) {
            error_out = "failed to subscribe to GlobalShortcuts portal signals";
            CleanupBus();
            return false;
        }

        const std::string bind_token = token_base + "_bind";
        const std::string bind_req_path = PortalRequestPath(unique_name, bind_token);
        ResponseWaiter bind_waiter;
        sd_bus_slot* bind_slot = nullptr;
        if (sd_bus_match_signal(bus_, &bind_slot, kPortalBusName, bind_req_path.c_str(),
                                kPortalRequestIface, "Response", OnPortalResponse,
                                &bind_waiter) < 0) {
            error_out = "failed to subscribe to portal BindShortcuts Response";
            CleanupBus();
            return false;
        }

        msg = nullptr;
        rc = sd_bus_message_new_method_call(bus_, &msg, kPortalBusName, kPortalObjectPath,
                                            kPortalGlobalShortcutsIface, "BindShortcuts");
        if (rc >= 0) {
            rc = sd_bus_message_append(msg, "o", session_handle_.c_str());
        }
        if (rc >= 0) {
            rc = sd_bus_message_open_container(msg, 'a', "(sa{sv})");
        }
        for (const PortalShortcutSpec& spec : shortcuts) {
            if (rc < 0) {
                break;
            }
            rc = sd_bus_message_open_container(msg, 'r', "sa{sv}");
            if (rc >= 0) {
                rc = sd_bus_message_append(msg, "s", spec.id.c_str());
            }
            if (rc >= 0) {
                rc = sd_bus_message_open_container(msg, 'a', "{sv}");
            }
            if (rc >= 0) {
                rc = sd_bus_message_append(msg, "{sv}", "description", "s",
                                           spec.description.c_str());
            }
            if (rc >= 0 && !spec.preferred_trigger.empty()) {
                rc = sd_bus_message_append(msg, "{sv}", "preferred_trigger", "s",
                                           spec.preferred_trigger.c_str());
            }
            if (rc >= 0) {
                rc = sd_bus_message_close_container(msg);
            }
            if (rc >= 0) {
                rc = sd_bus_message_close_container(msg);
            }
        }
        if (rc >= 0) {
            rc = sd_bus_message_close_container(msg);
        }
        if (rc >= 0) {
            rc = sd_bus_message_append(msg, "s", "");  // parent_window
        }
        if (rc >= 0) {
            rc = sd_bus_message_open_container(msg, 'a', "{sv}");
        }
        if (rc >= 0) {
            rc = sd_bus_message_append(msg, "{sv}", "handle_token", "s", bind_token.c_str());
        }
        if (rc >= 0) {
            rc = sd_bus_message_close_container(msg);
        }
        reply = nullptr;
        if (rc >= 0) {
            rc = sd_bus_call(bus_, msg, kMethodTimeoutUsec, &error, &reply);
        }
        sd_bus_message_unref(msg);
        if (reply != nullptr) {
            sd_bus_message_unref(reply);
        }
        if (rc < 0) {
            error_out = error.message != nullptr
                            ? std::string("BindShortcuts failed: ") + error.message
                            : "BindShortcuts D-Bus call failed";
            sd_bus_error_free(&error);
            sd_bus_slot_unref(bind_slot);
            CleanupBus();
            return false;
        }
        sd_bus_error_free(&error);

        WaitForResponse(bind_waiter, kResponseTimeoutMs);
        sd_bus_slot_unref(bind_slot);
        if (!bind_waiter.done || bind_waiter.code != 0) {
            error_out = "portal BindShortcuts rejected (code=" +
                        std::to_string(bind_waiter.code) + ")";
            CleanupBus();
            return false;
        }

        session_handle_out = session_handle_;
        running_.store(true);
        thread_ = std::thread([this] { Loop(); });
        return true;
    }

    void Stop() override {
        running_.store(false);
        if (thread_.joinable()) {
            thread_.join();
        }
        if (bus_ != nullptr && !session_handle_.empty()) {
            sd_bus_message* msg = nullptr;
            if (sd_bus_message_new_method_call(bus_, &msg, kPortalBusName,
                                               session_handle_.c_str(), kPortalSessionIface,
                                               "Close") >= 0) {
                sd_bus_error error = SD_BUS_ERROR_NULL;
                sd_bus_message* reply = nullptr;
                (void)sd_bus_call(bus_, msg, kMethodTimeoutUsec, &error, &reply);
                sd_bus_error_free(&error);
                if (reply != nullptr) {
                    sd_bus_message_unref(reply);
                }
                sd_bus_message_unref(msg);
            }
        }
        CleanupBus();
    }

private:
    void WaitForResponse(ResponseWaiter& waiter, int timeout_ms) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!waiter.done && std::chrono::steady_clock::now() < deadline) {
            while (sd_bus_process(bus_, nullptr) > 0) {
                if (waiter.done) {
                    return;
                }
            }
            (void)sd_bus_wait(bus_, 50ULL * 1000ULL);
        }
    }

    void Loop() {
        while (running_.load()) {
            while (running_.load() && sd_bus_process(bus_, nullptr) > 0) {
            }
            if (!running_.load()) {
                break;
            }
            const int rc = sd_bus_wait(bus_, 100ULL * 1000ULL);
            if (rc < 0 && rc != -EINTR) {
                break;
            }
        }
    }

    void HandleShortcut(sd_bus_message* msg, bool activated) {
        const char* handle = nullptr;
        const char* shortcut_id = nullptr;
        std::uint64_t ts = 0;
        if (sd_bus_message_read(msg, "ost", &handle, &shortcut_id, &ts) < 0) {
            return;
        }
        if (handle == nullptr || shortcut_id == nullptr || session_handle_ != handle) {
            return;
        }
        if (callbacks_.on_shortcut) {
            callbacks_.on_shortcut(shortcut_id, activated, NowMonotonicMs());
        }
    }

    static int OnActivatedSignal(sd_bus_message* msg, void* userdata, sd_bus_error*) {
        static_cast<NativeSdBusPortalBackend*>(userdata)->HandleShortcut(msg, true);
        return 0;
    }

    static int OnDeactivatedSignal(sd_bus_message* msg, void* userdata, sd_bus_error*) {
        static_cast<NativeSdBusPortalBackend*>(userdata)->HandleShortcut(msg, false);
        return 0;
    }

    static int OnSessionClosedSignal(sd_bus_message*, void* userdata, sd_bus_error*) {
        auto* self = static_cast<NativeSdBusPortalBackend*>(userdata);
        self->running_.store(false);
        if (self->callbacks_.on_session_closed) {
            self->callbacks_.on_session_closed(NowMonotonicMs());
        }
        return 0;
    }

    void CleanupBus() {
        if (activated_slot_ != nullptr) {
            sd_bus_slot_unref(activated_slot_);
            activated_slot_ = nullptr;
        }
        if (deactivated_slot_ != nullptr) {
            sd_bus_slot_unref(deactivated_slot_);
            deactivated_slot_ = nullptr;
        }
        if (closed_slot_ != nullptr) {
            sd_bus_slot_unref(closed_slot_);
            closed_slot_ = nullptr;
        }
        if (bus_ != nullptr) {
            sd_bus_flush_close_unref(bus_);
            bus_ = nullptr;
        }
        session_handle_.clear();
    }

    sd_bus* bus_ = nullptr;
    sd_bus_slot* activated_slot_ = nullptr;
    sd_bus_slot* deactivated_slot_ = nullptr;
    sd_bus_slot* closed_slot_ = nullptr;
    std::string session_handle_;
    Callbacks callbacks_;
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::uint64_t token_counter_ = 0;
};

}  // namespace

std::unique_ptr<IPortalBackend> CreateNativePortalBackend() {
    return std::make_unique<NativeSdBusPortalBackend>();
}

#else

std::unique_ptr<IPortalBackend> CreateNativePortalBackend() {
    return nullptr;
}

#endif

}  // namespace lwf::linuxportal

LinuxHotkeyPortal::LinuxHotkeyPortal(
    std::vector<Binding> bindings,
    std::unique_ptr<lwf::linuxportal::IPortalBackend> backend)
    : bindings_(std::move(bindings)),
      backend_(backend != nullptr ? std::move(backend)
                                  : lwf::linuxportal::CreateNativePortalBackend()) {}

LinuxHotkeyPortal::~LinuxHotkeyPortal() {
    Stop();
}

bool LinuxHotkeyPortal::PortalAvailable() {
    std::unique_ptr<lwf::linuxportal::IPortalBackend> backend =
        lwf::linuxportal::CreateNativePortalBackend();
    return backend != nullptr && backend->IsAvailable();
}

void LinuxHotkeyPortal::Start() {
    if (running_.load()) {
        return;
    }
    if (backend_ == nullptr) {
        throw std::runtime_error(
            "GlobalShortcuts portal backend not built (install libsystemd-dev and rebuild)");
    }

    std::vector<lwf::linuxportal::PortalShortcutSpec> specs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state_.BeginProbe();
        starting_ = true;
        pending_start_signals_.clear();
        specs = lwf::linuxportal::BuildShortcutSpecs(bindings_);
        if (specs.empty()) {
            starting_ = false;
        }
    }
    if (specs.empty()) {
        throw std::runtime_error("no hotkey bindings configured for GlobalShortcuts portal");
    }

    lwf::linuxportal::IPortalBackend::Callbacks callbacks;
    callbacks.on_shortcut = [this](const std::string& shortcut_id, bool activated,
                                   std::int64_t ts_ms) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (starting_) {
            pending_start_signals_.push_back(PendingSignal{false, shortcut_id, activated, ts_ms});
            return;
        }
        if (std::optional<EngineEvent> ev =
                state_.OnShortcutSignal(shortcut_id, activated, ts_ms);
            ev.has_value()) {
            events_.push_back(*ev);
        }
    };
    callbacks.on_session_closed = [this](std::int64_t ts_ms) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (starting_) {
                pending_start_signals_.push_back(PendingSignal{true, {}, false, ts_ms});
                running_.store(false);
                return;
            }
            if (std::optional<EngineEvent> ev = state_.OnSessionClosed(ts_ms); ev.has_value()) {
                events_.push_back(*ev);
            }
            running_.store(false);
        }
        lwf::Log::Warning("GlobalShortcuts portal session closed by desktop");
    };

    std::string session_handle;
    std::string error;
    if (!backend_->Start(specs, std::move(callbacks), session_handle, error)) {
        std::lock_guard<std::mutex> lock(mutex_);
        starting_ = false;
        pending_start_signals_.clear();
        (void)state_.OnCreateSessionResponse(1, {});
        throw std::runtime_error(error.empty() ? "GlobalShortcuts portal failed to start" : error);
    }

    std::string validation_error;
    bool saw_session_close = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        starting_ = false;
        if (!state_.OnVersionResult(lwf::linuxportal::kMinPortalVersion) ||
            !state_.OnCreateSessionResponse(0, session_handle) ||
            !state_.OnBindShortcutsResponse(0)) {
            validation_error = state_.LastError();
            pending_start_signals_.clear();
        } else {
            for (const PendingSignal& sig : pending_start_signals_) {
                if (sig.is_session_closed) {
                    if (std::optional<EngineEvent> ev = state_.OnSessionClosed(sig.ts_ms);
                        ev.has_value()) {
                        events_.push_back(*ev);
                    }
                    saw_session_close = true;
                    break;
                }
                if (std::optional<EngineEvent> ev =
                        state_.OnShortcutSignal(sig.shortcut_id, sig.activated, sig.ts_ms);
                    ev.has_value()) {
                    events_.push_back(*ev);
                }
            }
            pending_start_signals_.clear();
            if (saw_session_close) {
                validation_error = state_.LastError();
                running_.store(false);
            } else {
                running_.store(true);
            }
        }
    }
    if (saw_session_close) {
        lwf::Log::Warning("GlobalShortcuts portal session closed by desktop");
    }
    if (!validation_error.empty()) {
        backend_->Stop();
        throw std::runtime_error(validation_error);
    }
}

void LinuxHotkeyPortal::Stop() {
    running_.store(false);
    if (backend_ != nullptr) {
        backend_->Stop();
    }
    std::optional<EngineEvent> release;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        release = state_.Stop(lwf::linuxportal::NowMonotonicMs());
        if (release.has_value()) {
            events_.push_back(*release);
        }
    }
}

bool LinuxHotkeyPortal::PollEvent(EngineEvent& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (events_.empty()) {
        return false;
    }
    out = events_.front();
    events_.pop_front();
    return true;
}

void LinuxHotkeyPortal::SetCancelArmed(bool armed) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.SetCancelArmed(armed);
}

void LinuxHotkeyPortal::UpdateBindings(std::vector<Binding> bindings) {
    std::lock_guard<std::mutex> lock(mutex_);
    bindings_ = std::move(bindings);
    if (running_.load()) {
        lwf::Log::Info(
            "GlobalShortcuts portal bindings updated; restart the daemon to re-bind with the "
            "desktop portal");
    }
}

lwf::linuxportal::PortalShortcutState::Phase LinuxHotkeyPortal::Phase() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_.GetPhase();
}

std::string LinuxHotkeyPortal::SessionHandle() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_.SessionHandle();
}
