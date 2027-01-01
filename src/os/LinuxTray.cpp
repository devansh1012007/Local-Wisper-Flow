#include "os/LinuxTray.h"

#include "core/Log.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>

#ifdef LWF_HAVE_DBUS
#include <dbus/dbus.h>
#include <unistd.h>
#endif

namespace lwf::linuxtray {

namespace {

// Keep tooltips concise and bounded so malformed error strings cannot bloat
// D-Bus payloads or desktop panel popups.
constexpr std::size_t kMaxDetailChars = 120;

std::string TruncateDetail(const std::string& detail) {
    if (detail.size() <= kMaxDetailChars) {
        return detail;
    }
    return detail.substr(0, kMaxDetailChars - 3) + "...";
}

}  // namespace

LinuxTraySnapshot BuildTraySnapshot(LinuxTrayState state, bool dictation_enabled,
                                    const std::string& detail) {
    LinuxTraySnapshot snap;
    snap.state = state;
    snap.dictation_enabled = dictation_enabled;
    snap.title = "Local WisperFlow";
    snap.tooltip_title = "Local WisperFlow";
    snap.sni_status = "Active";

    switch (state) {
        case LinuxTrayState::Idle:
            snap.icon_name = "audio-input-microphone-symbolic";
            snap.tooltip_body = "Idle - ready to dictate";
            break;
        case LinuxTrayState::Listening:
            snap.icon_name = "microphone-sensitivity-high-symbolic";
            snap.tooltip_body = "Listening...";
            break;
        case LinuxTrayState::Transcribing:
            snap.icon_name = "emblem-synchronizing-symbolic";
            snap.tooltip_body = "Transcribing...";
            break;
        case LinuxTrayState::Error:
            snap.icon_name = "dialog-error-symbolic";
            snap.sni_status = "NeedsAttention";
            snap.tooltip_body = detail.empty() ? "Error - check logs"
                                               : "Error: " + TruncateDetail(detail);
            break;
        case LinuxTrayState::Paused:
            snap.icon_name = "microphone-disabled-symbolic";
            snap.tooltip_body = "Paused - dictation disabled";
            break;
        case LinuxTrayState::Sleeping:
            snap.icon_name = "weather-clear-night-symbolic";
            snap.tooltip_body = detail.empty() ? "Sleeping - models unloaded" : TruncateDetail(detail);
            break;
    }
    return snap;
}

std::vector<LinuxTrayMenuItem> BuildTrayMenu(LinuxTrayState state, bool dictation_enabled) {
    std::string status_label = "Status: ";
    switch (state) {
        case LinuxTrayState::Idle:
            status_label += "Idle";
            break;
        case LinuxTrayState::Listening:
            status_label += "Listening";
            break;
        case LinuxTrayState::Transcribing:
            status_label += "Transcribing";
            break;
        case LinuxTrayState::Error:
            status_label += "Error";
            break;
        case LinuxTrayState::Paused:
            status_label += "Paused";
            break;
        case LinuxTrayState::Sleeping:
            status_label += "Sleeping";
            break;
    }

    const bool sleeping = (state == LinuxTrayState::Sleeping);
    return {
        {kMenuIdStatus, status_label, false, true, false},
        {kMenuIdTogglePause, dictation_enabled ? "Pause Dictation" : "Resume Dictation", true,
         true, false},
        {kMenuIdOpenSettings, "Open Settings", true, true, false},
        {kMenuIdSleep, sleeping ? "Sleeping (models unloaded)" : "Sleep (Unload Models)",
         !sleeping, true, false},
        {kMenuIdSeparator, "", true, true, true},
        {kMenuIdRestart, "Restart Daemon", true, true, false},
        {kMenuIdQuit, "Quit", true, true, false},
    };
}

LinuxTrayAction ResolveTrayMenuAction(int menu_item_id) {
    switch (menu_item_id) {
        case kMenuIdTogglePause:
            return LinuxTrayAction::TogglePause;
        case kMenuIdOpenSettings:
            return LinuxTrayAction::OpenSettings;
        case kMenuIdSleep:
            return LinuxTrayAction::Sleep;
        case kMenuIdRestart:
            return LinuxTrayAction::Restart;
        case kMenuIdQuit:
            return LinuxTrayAction::Quit;
        default:
            return LinuxTrayAction::None;
    }
}

SniMethodKind ClassifySniMethod(std::string_view interface_name, std::string_view method_name) {
    if (interface_name == kSniInterface) {
        if (method_name == "Activate") {
            return SniMethodKind::Activate;
        }
        if (method_name == "ContextMenu") {
            return SniMethodKind::ContextMenu;
        }
        return SniMethodKind::Unknown;
    }
    if (interface_name == kDbusPropertiesInterface) {
        if (method_name == "Get") {
            return SniMethodKind::PropertiesGet;
        }
        if (method_name == "GetAll") {
            return SniMethodKind::PropertiesGetAll;
        }
        return SniMethodKind::Unknown;
    }
    if (interface_name == kDbusMenuInterface) {
        if (method_name == "GetLayout") {
            return SniMethodKind::MenuGetLayout;
        }
        if (method_name == "GetGroupProperties") {
            return SniMethodKind::MenuGetGroupProperties;
        }
        if (method_name == "GetProperty") {
            return SniMethodKind::MenuGetProperty;
        }
        if (method_name == "Event") {
            return SniMethodKind::MenuEvent;
        }
        return SniMethodKind::Unknown;
    }
    return SniMethodKind::Unknown;
}

#ifdef LWF_HAVE_DBUS
namespace {

void AppendVariantString(DBusMessageIter* dict, const char* key, const char* value) {
    DBusMessageIter entry;
    DBusMessageIter variant;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

void AppendVariantBool(DBusMessageIter* dict, const char* key, dbus_bool_t value) {
    DBusMessageIter entry;
    DBusMessageIter variant;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

void AppendVariantObjectPath(DBusMessageIter* dict, const char* key, const char* path) {
    DBusMessageIter entry;
    DBusMessageIter variant;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "o", &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_OBJECT_PATH, &path);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

void AppendToolTip(DBusMessageIter* iter, const LinuxTraySnapshot& snap) {
    DBusMessageIter tip;
    DBusMessageIter pixmaps;
    const char* icon = snap.icon_name.c_str();
    const char* title = snap.tooltip_title.c_str();
    const char* body = snap.tooltip_body.c_str();
    dbus_message_iter_open_container(iter, DBUS_TYPE_STRUCT, nullptr, &tip);
    dbus_message_iter_append_basic(&tip, DBUS_TYPE_STRING, &icon);
    dbus_message_iter_open_container(&tip, DBUS_TYPE_ARRAY, "(iiay)", &pixmaps);
    dbus_message_iter_close_container(&tip, &pixmaps);
    dbus_message_iter_append_basic(&tip, DBUS_TYPE_STRING, &title);
    dbus_message_iter_append_basic(&tip, DBUS_TYPE_STRING, &body);
    dbus_message_iter_close_container(iter, &tip);
}

void AppendSniProperty(DBusMessageIter* target, const char* prop,
                       const LinuxTraySnapshot& snap) {
    const std::string_view name(prop);
    if (name == "Category") {
        const char* val = "ApplicationStatus";
        dbus_message_iter_append_basic(target, DBUS_TYPE_STRING, &val);
    } else if (name == "Id") {
        const char* val = "local-wisper-flow";
        dbus_message_iter_append_basic(target, DBUS_TYPE_STRING, &val);
    } else if (name == "Title") {
        const char* val = snap.title.c_str();
        dbus_message_iter_append_basic(target, DBUS_TYPE_STRING, &val);
    } else if (name == "Status") {
        const char* val = snap.sni_status.c_str();
        dbus_message_iter_append_basic(target, DBUS_TYPE_STRING, &val);
    } else if (name == "IconName") {
        const char* val = snap.icon_name.c_str();
        dbus_message_iter_append_basic(target, DBUS_TYPE_STRING, &val);
    } else if (name == "Menu") {
        const char* val = kDbusMenuPath;
        dbus_message_iter_append_basic(target, DBUS_TYPE_OBJECT_PATH, &val);
    } else if (name == "ItemIsMenu") {
        dbus_bool_t val = FALSE;
        dbus_message_iter_append_basic(target, DBUS_TYPE_BOOLEAN, &val);
    } else if (name == "ToolTip") {
        AppendToolTip(target, snap);
    }
}

void EmitSniSignal(DBusConnection* conn, const char* signal_name, const char* arg = nullptr) {
    DBusMessage* sig = dbus_message_new_signal(kSniObjectPath, kSniInterface, signal_name);
    if (sig == nullptr) {
        return;
    }
    if (arg != nullptr) {
        dbus_message_append_args(sig, DBUS_TYPE_STRING, &arg, DBUS_TYPE_INVALID);
    }
    dbus_connection_send(conn, sig, nullptr);
    dbus_message_unref(sig);
}

void EmitLayoutUpdated(DBusConnection* conn, std::uint32_t revision) {
    DBusMessage* sig = dbus_message_new_signal(kDbusMenuPath, kDbusMenuInterface, "LayoutUpdated");
    if (sig == nullptr) {
        return;
    }
    dbus_int32_t parent = kMenuIdRoot;
    dbus_message_append_args(sig, DBUS_TYPE_UINT32, &revision, DBUS_TYPE_INT32, &parent,
                             DBUS_TYPE_INVALID);
    dbus_connection_send(conn, sig, nullptr);
    dbus_message_unref(sig);
}

void AppendMenuItemNode(DBusMessageIter* parent_children, const LinuxTrayMenuItem& item) {
    DBusMessageIter variant;
    DBusMessageIter node;
    DBusMessageIter props;
    DBusMessageIter children;
    dbus_message_iter_open_container(parent_children, DBUS_TYPE_VARIANT, "(ia{sv}av)", &variant);
    dbus_message_iter_open_container(&variant, DBUS_TYPE_STRUCT, nullptr, &node);
    dbus_int32_t id = item.id;
    dbus_message_iter_append_basic(&node, DBUS_TYPE_INT32, &id);
    dbus_message_iter_open_container(&node, DBUS_TYPE_ARRAY, "{sv}", &props);
    if (item.separator) {
        AppendVariantString(&props, "type", "separator");
    } else {
        AppendVariantString(&props, "label", item.label.c_str());
    }
    AppendVariantBool(&props, "enabled", item.enabled ? TRUE : FALSE);
    AppendVariantBool(&props, "visible", item.visible ? TRUE : FALSE);
    dbus_message_iter_close_container(&node, &props);
    dbus_message_iter_open_container(&node, DBUS_TYPE_ARRAY, "v", &children);
    dbus_message_iter_close_container(&node, &children);
    dbus_message_iter_close_container(&variant, &node);
    dbus_message_iter_close_container(parent_children, &variant);
}

}  // namespace
#endif  // LWF_HAVE_DBUS

struct LinuxTray::Impl {
    mutable std::mutex mutex;
    LinuxTraySnapshot snapshot = BuildTraySnapshot(LinuxTrayState::Idle, true);
    std::uint32_t menu_revision = 1;
    std::deque<LinuxTrayAction> actions;
    std::atomic<bool> running{false};
    std::atomic<bool> stop{false};
    std::atomic<bool> dirty{false};
    std::thread worker;

#ifdef LWF_HAVE_DBUS
    DBusConnection* conn = nullptr;
    std::string service_name;

    DBusHandlerResult HandleMessage(DBusMessage* msg) {
        const char* iface = dbus_message_get_interface(msg);
        const char* member = dbus_message_get_member(msg);
        if (iface == nullptr || member == nullptr) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        const SniMethodKind kind = ClassifySniMethod(iface, member);
        if (kind == SniMethodKind::Unknown) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        LinuxTraySnapshot snap;
        std::uint32_t rev = 1;
        {
            std::lock_guard<std::mutex> lock(mutex);
            snap = snapshot;
            rev = menu_revision;
        }

        DBusMessage* reply = dbus_message_new_method_return(msg);
        if (reply == nullptr) {
            return DBUS_HANDLER_RESULT_NEED_MEMORY;
        }

        switch (kind) {
            case SniMethodKind::Activate: {
                std::lock_guard<std::mutex> lock(mutex);
                actions.push_back(LinuxTrayAction::OpenSettings);
                break;
            }
            case SniMethodKind::ContextMenu:
                break;
            case SniMethodKind::PropertiesGet: {
                const char* req_iface = nullptr;
                const char* req_prop = nullptr;
                DBusError err;
                dbus_error_init(&err);
                if (!dbus_message_get_args(msg, &err, DBUS_TYPE_STRING, &req_iface,
                                           DBUS_TYPE_STRING, &req_prop, DBUS_TYPE_INVALID)) {
                    dbus_error_free(&err);
                    dbus_message_unref(reply);
                    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
                }
                if (std::string_view(req_iface) != kSniInterface || req_prop == nullptr) {
                    dbus_message_unref(reply);
                    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
                }
                const char* sig = nullptr;
                const std::string_view prop(req_prop);
                if (prop == "Category" || prop == "Id" || prop == "Title" || prop == "Status" ||
                    prop == "IconName") {
                    sig = "s";
                } else if (prop == "Menu") {
                    sig = "o";
                } else if (prop == "ItemIsMenu") {
                    sig = "b";
                } else if (prop == "ToolTip") {
                    sig = "(sa(iiay)ss)";
                } else {
                    dbus_message_unref(reply);
                    DBusMessage* err_reply = dbus_message_new_error(
                        msg, DBUS_ERROR_UNKNOWN_PROPERTY, "Unknown StatusNotifierItem property");
                    if (err_reply != nullptr) {
                        dbus_connection_send(conn, err_reply, nullptr);
                        dbus_message_unref(err_reply);
                    }
                    return DBUS_HANDLER_RESULT_HANDLED;
                }
                DBusMessageIter iter;
                DBusMessageIter variant;
                dbus_message_iter_init_append(reply, &iter);
                dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, sig, &variant);
                AppendSniProperty(&variant, req_prop, snap);
                dbus_message_iter_close_container(&iter, &variant);
                break;
            }
            case SniMethodKind::PropertiesGetAll: {
                DBusMessageIter iter;
                DBusMessageIter dict;
                dbus_message_iter_init_append(reply, &iter);
                dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
                AppendVariantString(&dict, "Category", "ApplicationStatus");
                AppendVariantString(&dict, "Id", "local-wisper-flow");
                AppendVariantString(&dict, "Title", snap.title.c_str());
                AppendVariantString(&dict, "Status", snap.sni_status.c_str());
                AppendVariantString(&dict, "IconName", snap.icon_name.c_str());
                AppendVariantObjectPath(&dict, "Menu", kDbusMenuPath);
                AppendVariantBool(&dict, "ItemIsMenu", FALSE);
                {
                    DBusMessageIter entry;
                    DBusMessageIter variant;
                    const char* key = "ToolTip";
                    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
                    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
                    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "(sa(iiay)ss)",
                                                     &variant);
                    AppendToolTip(&variant, snap);
                    dbus_message_iter_close_container(&entry, &variant);
                    dbus_message_iter_close_container(&dict, &entry);
                }
                dbus_message_iter_close_container(&iter, &dict);
                break;
            }
            case SniMethodKind::MenuGetLayout: {
                dbus_int32_t parent_id = kMenuIdRoot;
                DBusMessageIter req_iter;
                if (dbus_message_iter_init(msg, &req_iter) &&
                    dbus_message_iter_get_arg_type(&req_iter) == DBUS_TYPE_INT32) {
                    dbus_message_iter_get_basic(&req_iter, &parent_id);
                }
                const auto items = BuildTrayMenu(snap.state, snap.dictation_enabled);
                DBusMessageIter iter;
                DBusMessageIter root;
                DBusMessageIter root_props;
                DBusMessageIter children;
                dbus_message_iter_init_append(reply, &iter);
                dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &rev);
                dbus_message_iter_open_container(&iter, DBUS_TYPE_STRUCT, nullptr, &root);
                dbus_message_iter_append_basic(&root, DBUS_TYPE_INT32, &parent_id);
                dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{sv}", &root_props);
                if (parent_id == kMenuIdRoot) {
                    AppendVariantString(&root_props, "children-display", "submenu");
                } else {
                    for (const LinuxTrayMenuItem& item : items) {
                        if (item.id == parent_id) {
                            if (item.separator) {
                                AppendVariantString(&root_props, "type", "separator");
                            } else {
                                AppendVariantString(&root_props, "label", item.label.c_str());
                            }
                            AppendVariantBool(&root_props, "enabled", item.enabled ? TRUE : FALSE);
                            AppendVariantBool(&root_props, "visible", item.visible ? TRUE : FALSE);
                            break;
                        }
                    }
                }
                dbus_message_iter_close_container(&root, &root_props);
                dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "v", &children);
                if (parent_id == kMenuIdRoot) {
                    for (const LinuxTrayMenuItem& item : items) {
                        AppendMenuItemNode(&children, item);
                    }
                }
                dbus_message_iter_close_container(&root, &children);
                dbus_message_iter_close_container(&iter, &root);
                break;
            }
            case SniMethodKind::MenuGetGroupProperties: {
                DBusMessageIter iter;
                DBusMessageIter arr;
                dbus_message_iter_init_append(reply, &iter);
                dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "(ia{sv})", &arr);
                dbus_message_iter_close_container(&iter, &arr);
                break;
            }
            case SniMethodKind::MenuGetProperty: {
                DBusMessageIter iter;
                DBusMessageIter variant;
                const char* empty = "";
                dbus_message_iter_init_append(reply, &iter);
                dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "s", &variant);
                dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &empty);
                dbus_message_iter_close_container(&iter, &variant);
                break;
            }
            case SniMethodKind::MenuEvent: {
                dbus_int32_t item_id = 0;
                const char* event_id = nullptr;
                DBusMessageIter iter;
                if (dbus_message_iter_init(msg, &iter) &&
                    dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_INT32) {
                    dbus_message_iter_get_basic(&iter, &item_id);
                    if (dbus_message_iter_next(&iter) &&
                        dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_STRING) {
                        dbus_message_iter_get_basic(&iter, &event_id);
                    }
                }
                if (event_id != nullptr && std::string_view(event_id) == "clicked") {
                    const LinuxTrayAction action = ResolveTrayMenuAction(item_id);
                    if (action != LinuxTrayAction::None) {
                        std::lock_guard<std::mutex> lock(mutex);
                        actions.push_back(action);
                    }
                }
                break;
            }
            case SniMethodKind::Unknown:
                break;
        }

        dbus_connection_send(conn, reply, nullptr);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    static DBusHandlerResult StaticFilter(DBusConnection*, DBusMessage* msg, void* user_data) {
        return static_cast<Impl*>(user_data)->HandleMessage(msg);
    }

    void RunLoop() {
        while (!stop.load()) {
            if (dirty.exchange(false)) {
                LinuxTraySnapshot snap;
                std::uint32_t rev = 1;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    snap = snapshot;
                    rev = menu_revision;
                }
                EmitSniSignal(conn, "NewIcon");
                EmitSniSignal(conn, "NewToolTip");
                EmitSniSignal(conn, "NewStatus", snap.sni_status.c_str());
                EmitLayoutUpdated(conn, rev);
            }
            if (!dbus_connection_read_write_dispatch(conn, 100)) {
                lwf::Log::Info("tray: D-Bus session disconnected; disabling tray indicator");
                break;
            }
        }
        running.store(false);
    }
#endif  // LWF_HAVE_DBUS
};

LinuxTray::LinuxTray() : impl_(std::make_unique<Impl>()) {}

LinuxTray::~LinuxTray() {
    Stop();
}

bool LinuxTray::DbusAvailable() {
#ifdef LWF_HAVE_DBUS
    const char* addr = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    return addr != nullptr && addr[0] != '\0';
#else
    return false;
#endif
}

bool LinuxTray::Start() {
    if (impl_->running.load()) {
        return true;
    }
#ifndef LWF_HAVE_DBUS
    lwf::Log::Info("tray: built without libdbus-1; StatusNotifierItem indicator disabled");
    return false;
#else
    if (!DbusAvailable()) {
        lwf::Log::Info("tray: no D-Bus session bus; StatusNotifierItem indicator disabled");
        return false;
    }

    DBusError err;
    dbus_error_init(&err);
    DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (dbus_error_is_set(&err) || conn == nullptr) {
        if (dbus_error_is_set(&err)) {
            dbus_error_free(&err);
        }
        lwf::Log::Info("tray: failed to connect to session D-Bus; continuing without tray");
        return false;
    }
    // DECISION: Never let a disappearing desktop D-Bus session call _exit(1)
    // inside the dictation daemon.
    dbus_connection_set_exit_on_disconnect(conn, FALSE);

    const std::string service =
        std::string(kSniBusPrefix) + std::to_string(::getpid()) + "-1";
    const int name_rc = dbus_bus_request_name(conn, service.c_str(),
                                              DBUS_NAME_FLAG_REPLACE_EXISTING, &err);
    if (dbus_error_is_set(&err) || name_rc != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        if (dbus_error_is_set(&err)) {
            dbus_error_free(&err);
        }
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        lwf::Log::Info("tray: could not claim StatusNotifierItem bus name; continuing headless");
        return false;
    }

    DBusObjectPathVTable vtable{};
    vtable.message_function = &Impl::StaticFilter;
    if (!dbus_connection_register_object_path(conn, kSniObjectPath, &vtable, impl_.get()) ||
        !dbus_connection_register_object_path(conn, kDbusMenuPath, &vtable, impl_.get())) {
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        lwf::Log::Warning("tray: failed to register D-Bus object paths; continuing without tray");
        return false;
    }

    DBusMessage* reg = dbus_message_new_method_call(kSniWatcherService, kSniWatcherPath,
                                                    kSniWatcherInterface,
                                                    "RegisterStatusNotifierItem");
    if (reg == nullptr) {
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return false;
    }
    const char* service_cstr = service.c_str();
    dbus_message_append_args(reg, DBUS_TYPE_STRING, &service_cstr, DBUS_TYPE_INVALID);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(conn, reg, 1000, &err);
    dbus_message_unref(reg);
    if (reply != nullptr) {
        dbus_message_unref(reply);
    }
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        lwf::Log::Info("tray: no StatusNotifierWatcher on session bus; continuing without tray");
        return false;
    }

    impl_->conn = conn;
    impl_->service_name = service;
    impl_->stop.store(false);
    impl_->running.store(true);
    impl_->worker = std::thread([this] { impl_->RunLoop(); });
    lwf::Log::Info("tray: StatusNotifierItem registered (" + service + ")");
    return true;
#endif
}

void LinuxTray::Stop() {
    impl_->stop.store(true);
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
    impl_->running.store(false);
#ifdef LWF_HAVE_DBUS
    if (impl_->conn != nullptr) {
        dbus_connection_close(impl_->conn);
        dbus_connection_unref(impl_->conn);
        impl_->conn = nullptr;
    }
#endif
}

bool LinuxTray::IsRunning() const {
    return impl_->running.load();
}

bool LinuxTray::UpdateState(LinuxTrayState state, bool dictation_enabled,
                            const std::string& detail) {
    const LinuxTraySnapshot next = BuildTraySnapshot(state, dictation_enabled, detail);
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->snapshot == next) {
        return false;
    }
    impl_->snapshot = next;
    ++impl_->menu_revision;
    impl_->dirty.store(true);
    return true;
}

bool LinuxTray::PollAction(LinuxTrayAction& out) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->actions.empty()) {
        return false;
    }
    out = impl_->actions.front();
    impl_->actions.pop_front();
    return true;
}

void LinuxTray::EnqueueAction(LinuxTrayAction action) {
    if (action == LinuxTrayAction::None) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->actions.push_back(action);
}

LinuxTraySnapshot LinuxTray::CurrentSnapshot() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->snapshot;
}

std::uint32_t LinuxTray::MenuRevision() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->menu_revision;
}

}  // namespace lwf::linuxtray
