#include "os/LinuxHotkeyPortal.h"

#include <doctest/doctest.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace lwf::linuxportal;

class FakePortalBackend final : public IPortalBackend {
public:
    bool available = true;
    bool start_ok = true;
    std::string start_session_handle = "/org/freedesktop/portal/desktop/session/1_42/lwf_1";
    std::string start_error = "portal denied";
    int start_calls = 0;
    int stop_calls = 0;
    std::vector<PortalShortcutSpec> bound_shortcuts;
    Callbacks saved_callbacks;

    bool IsAvailable() override { return available; }

    bool Start(const std::vector<PortalShortcutSpec>& shortcuts,
               Callbacks callbacks,
               std::string& session_handle_out,
               std::string& error_out) override {
        ++start_calls;
        bound_shortcuts = shortcuts;
        saved_callbacks = std::move(callbacks);
        if (!start_ok) {
            error_out = start_error;
            return false;
        }
        session_handle_out = start_session_handle;
        return true;
    }

    void Stop() override { ++stop_calls; }

    void EmitShortcut(const std::string& id, bool activated, std::int64_t ts_ms) {
        if (saved_callbacks.on_shortcut) {
            saved_callbacks.on_shortcut(id, activated, ts_ms);
        }
    }

    void EmitSessionClosed(std::int64_t ts_ms) {
        if (saved_callbacks.on_session_closed) {
            saved_callbacks.on_session_closed(ts_ms);
        }
    }
};

Binding MakeBinding(BindingRole role, std::vector<std::uint32_t> keys) {
    Binding b;
    b.role = role;
    b.keys = std::move(keys);
    return b;
}

}  // namespace

TEST_CASE("portal shortcut ids round-trip all BindingRoles") {
    for (BindingRole role : {BindingRole::PushToTalk, BindingRole::HandsFreeToggle,
                             BindingRole::Cancel, BindingRole::CommandMode,
                             BindingRole::PasteLast}) {
        const std::string id = ShortcutIdForRole(role);
        const auto parsed = RoleFromShortcutId(id);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == role);
        CHECK(std::string(DescriptionForRole(role)).size() > 0);
    }
    CHECK_FALSE(RoleFromShortcutId("").has_value());
    CHECK_FALSE(RoleFromShortcutId("unknown").has_value());
}

TEST_CASE("portal preferred trigger formats chords and rejects unmappable keys") {
    CHECK(BuildPreferredTrigger(MakeBinding(BindingRole::PushToTalk,
                                            {HotkeyBinding::kCtrl, HotkeyBinding::kWin})) ==
          "CTRL+LOGO");
    CHECK(BuildPreferredTrigger(MakeBinding(BindingRole::HandsFreeToggle,
                                            {HotkeyBinding::kAlt, HotkeyBinding::kSpace})) ==
          "ALT+space");
    CHECK(BuildPreferredTrigger(MakeBinding(BindingRole::PasteLast,
                                            {HotkeyBinding::kCtrl, HotkeyBinding::kShift,
                                             static_cast<std::uint32_t>('V')})) ==
          "CTRL+SHIFT+v");
    CHECK(BuildPreferredTrigger(MakeBinding(BindingRole::CommandMode, {HotkeyBinding::kF1})) ==
          "F1");
    CHECK(BuildPreferredTrigger(MakeBinding(BindingRole::Cancel, {HotkeyBinding::kEscape})) ==
          "Escape");
    CHECK(BuildPreferredTrigger(MakeBinding(BindingRole::PushToTalk, {})).empty());
    CHECK(BuildPreferredTrigger(MakeBinding(BindingRole::PushToTalk, {0xFFFF})).empty());
}

TEST_CASE("portal shortcut specs deduplicate by role") {
    std::vector<Binding> bindings = {
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kCtrl, HotkeyBinding::kWin}),
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kRightAlt}),
        MakeBinding(BindingRole::Cancel, {HotkeyBinding::kEscape}),
    };
    const auto specs = BuildShortcutSpecs(bindings);
    REQUIRE(specs.size() == 2);
    CHECK(specs[0].id == "ptt");
    CHECK(specs[0].preferred_trigger == "CTRL+LOGO");
    CHECK(specs[1].id == "cancel");
    CHECK(specs[1].preferred_trigger == "Escape");
}

TEST_CASE("portal request path sanitizes sender and token") {
    CHECK(SanitizeToken("lwf_123-abc/../../evil") == "lwf_123abcevil");
    CHECK(PortalRequestPath(":1.42", "tok_1") ==
          "/org/freedesktop/portal/desktop/request/1_42/tok_1");
    CHECK(PortalRequestPath(":1.42", "bad/../tok") ==
          "/org/freedesktop/portal/desktop/request/1_42/badtok");
    CHECK(PortalRequestPath("", "tok_1").empty());
    CHECK(PortalRequestPath(":1.42", "../").empty());
}

TEST_CASE("portal version parser handles common D-Bus text representations") {
    CHECK(ParsePortalVersionText("(<uint32 1>,)") == 1u);
    CHECK(ParsePortalVersionText("uint32 2") == 2u);
    CHECK(ParsePortalVersionText("1") == 1u);
    CHECK_FALSE(ParsePortalVersionText("").has_value());
    CHECK_FALSE(ParsePortalVersionText("no digits").has_value());
    CHECK_FALSE(ParsePortalVersionText("99999999999999999").has_value());
}

TEST_CASE("portal state machine enforces lifecycle and rejects bad responses") {
    PortalShortcutState state;
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Idle);

    // Signals before Active are ignored.
    CHECK_FALSE(state.OnShortcutSignal("ptt", true, 10).has_value());

    state.BeginProbe();
    CHECK_FALSE(state.OnVersionResult(0));
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Failed);

    state.BeginProbe();
    REQUIRE(state.OnVersionResult(1));
    CHECK_FALSE(state.OnCreateSessionResponse(1, "/session/1"));
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Failed);

    state.BeginProbe();
    REQUIRE(state.OnVersionResult(1));
    CHECK_FALSE(state.OnCreateSessionResponse(0, ""));
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Failed);

    state.BeginProbe();
    REQUIRE(state.OnVersionResult(1));
    REQUIRE(state.OnCreateSessionResponse(0, "/session/1"));
    CHECK_FALSE(state.OnBindShortcutsResponse(2));
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Failed);

    state.BeginProbe();
    REQUIRE(state.OnVersionResult(1));
    REQUIRE(state.OnCreateSessionResponse(0, "/session/1"));
    REQUIRE(state.OnBindShortcutsResponse(0));
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Active);
    CHECK(state.SessionHandle() == "/session/1");
}

TEST_CASE("portal state machine translates signals and releases held PTT on close or stop") {
    PortalShortcutState state;
    state.BeginProbe();
    REQUIRE(state.OnVersionResult(1));
    REQUIRE(state.OnCreateSessionResponse(0, "/session/1"));
    REQUIRE(state.OnBindShortcutsResponse(0));

    // Unknown shortcut and orphan release ignored.
    CHECK_FALSE(state.OnShortcutSignal("nope", true, 1).has_value());
    CHECK_FALSE(state.OnShortcutSignal("ptt", false, 2).has_value());

    // PTT press/duplicate/release.
    auto press = state.OnShortcutSignal("ptt", true, 100);
    REQUIRE(press.has_value());
    CHECK(press->type == EngineEventType::PttPress);
    CHECK(press->timestamp_ms == 100);
    CHECK_FALSE(state.OnShortcutSignal("ptt", true, 110).has_value());

    auto rel = state.OnShortcutSignal("ptt", false, 200);
    REQUIRE(rel.has_value());
    CHECK(rel->type == EngineEventType::PttRelease);
    CHECK(rel->timestamp_ms == 200);

    // Cancel gated by SetCancelArmed.
    CHECK_FALSE(state.OnShortcutSignal("cancel", true, 210).has_value());
    state.SetCancelArmed(true);
    auto cancel = state.OnShortcutSignal("cancel", true, 220);
    REQUIRE(cancel.has_value());
    CHECK(cancel->type == EngineEventType::Cancel);
    CHECK_FALSE(state.OnShortcutSignal("cancel", false, 230).has_value());

    // Toggle / CommandMode / PasteLast fire on press only.
    auto toggle = state.OnShortcutSignal("toggle", true, 240);
    REQUIRE(toggle.has_value());
    CHECK(toggle->type == EngineEventType::Toggle);
    CHECK_FALSE(state.OnShortcutSignal("toggle", false, 241).has_value());

    auto cmd = state.OnShortcutSignal("command", true, 250);
    REQUIRE(cmd.has_value());
    CHECK(cmd->type == EngineEventType::CommandMode);

    auto paste = state.OnShortcutSignal("paste-last", true, 260);
    REQUIRE(paste.has_value());
    CHECK(paste->type == EngineEventType::PasteLast);

    // Held PTT is released on session close.
    REQUIRE(state.OnShortcutSignal("ptt", true, 300).has_value());
    auto close_rel = state.OnSessionClosed(310);
    REQUIRE(close_rel.has_value());
    CHECK(close_rel->type == EngineEventType::PttRelease);
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Failed);
    CHECK_FALSE(state.PttHeld());

    // Held PTT is released on Stop.
    state.BeginProbe();
    REQUIRE(state.OnVersionResult(1));
    REQUIRE(state.OnCreateSessionResponse(0, "/session/2"));
    REQUIRE(state.OnBindShortcutsResponse(0));
    REQUIRE(state.OnShortcutSignal("ptt", true, 400).has_value());
    auto stop_rel = state.Stop(410);
    REQUIRE(stop_rel.has_value());
    CHECK(stop_rel->type == EngineEventType::PttRelease);
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Stopped);
}

TEST_CASE("LinuxHotkeyPortal delivers events through fake backend and cleans up on Stop") {
    auto backend = std::make_unique<FakePortalBackend>();
    FakePortalBackend* raw = backend.get();
    std::vector<Binding> bindings = {
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kCtrl, HotkeyBinding::kWin}),
        MakeBinding(BindingRole::Cancel, {HotkeyBinding::kEscape}),
    };

    LinuxHotkeyPortal listener(bindings, std::move(backend));
    listener.Start();
    CHECK(raw->start_calls == 1);
    CHECK(raw->bound_shortcuts.size() == 2);
    CHECK(listener.Phase() == PortalShortcutState::Phase::Active);
    CHECK(listener.SessionHandle() == raw->start_session_handle);

    raw->EmitShortcut("ptt", true, 1000);
    EngineEvent ev;
    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::PttPress);
    CHECK(ev.timestamp_ms == 1000);

    // Cancel ignored while disarmed, delivered when armed.
    raw->EmitShortcut("cancel", true, 1050);
    CHECK_FALSE(listener.PollEvent(ev));
    listener.SetCancelArmed(true);
    raw->EmitShortcut("cancel", true, 1060);
    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::Cancel);

    // Stop while PTT is held emits synthetic release and closes backend.
    listener.Stop();
    CHECK(raw->stop_calls >= 1);
    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::PttRelease);
    CHECK_FALSE(listener.PollEvent(ev));
}

TEST_CASE("LinuxHotkeyPortal propagates backend failure and handles empty session handle") {
    auto fail_backend = std::make_unique<FakePortalBackend>();
    fail_backend->start_ok = false;
    fail_backend->start_error = "user cancelled dialog";

    std::vector<Binding> bindings = {
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kCtrl, HotkeyBinding::kWin}),
    };
    LinuxHotkeyPortal failing(bindings, std::move(fail_backend));
    CHECK_THROWS_AS(failing.Start(), std::runtime_error);
    CHECK(failing.Phase() == PortalShortcutState::Phase::Failed);

    auto empty_handle_backend = std::make_unique<FakePortalBackend>();
    empty_handle_backend->start_session_handle.clear();
    FakePortalBackend* raw = empty_handle_backend.get();

    LinuxHotkeyPortal bad_handle(bindings, std::move(empty_handle_backend));
    CHECK_THROWS_AS(bad_handle.Start(), std::runtime_error);
    CHECK(raw->stop_calls >= 1);
    CHECK(bad_handle.Phase() == PortalShortcutState::Phase::Failed);
}

TEST_CASE("LinuxHotkeyPortal handles session close while PTT is held") {
    auto backend = std::make_unique<FakePortalBackend>();
    FakePortalBackend* raw = backend.get();
    std::vector<Binding> bindings = {
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kCtrl, HotkeyBinding::kWin}),
    };

    LinuxHotkeyPortal listener(bindings, std::move(backend));
    listener.Start();
    raw->EmitShortcut("ptt", true, 500);
    EngineEvent ev;
    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::PttPress);

    raw->EmitSessionClosed(550);
    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::PttRelease);
    CHECK(listener.Phase() == PortalShortcutState::Phase::Failed);
}

TEST_CASE("LinuxHotkeyPortal rejects empty bindings list") {
    auto backend = std::make_unique<FakePortalBackend>();
    LinuxHotkeyPortal listener({}, std::move(backend));
    CHECK_THROWS_AS(listener.Start(), std::runtime_error);
}

TEST_CASE("LinuxHotkeyPortal preserves early shortcut signals fired during Start") {
    class EarlySignalBackend final : public IPortalBackend {
    public:
        bool IsAvailable() override { return true; }
        bool Start(const std::vector<PortalShortcutSpec>&,
                   Callbacks callbacks,
                   std::string& session_handle_out,
                   std::string&) override {
            saved_callbacks = std::move(callbacks);
            saved_callbacks.on_shortcut("ptt", true, 777);
            saved_callbacks.on_shortcut("ptt", false, 888);
            session_handle_out = "/org/freedesktop/portal/desktop/session/1_42/early";
            return true;
        }
        void Stop() override {}
        Callbacks saved_callbacks;
    };

    std::vector<Binding> bindings = {
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kCtrl, HotkeyBinding::kWin}),
    };
    LinuxHotkeyPortal listener(bindings, std::make_unique<EarlySignalBackend>());
    listener.Start();
    CHECK(listener.Phase() == PortalShortcutState::Phase::Active);

    EngineEvent ev;
    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::PttPress);
    CHECK(ev.timestamp_ms == 777);

    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::PttRelease);
    CHECK(ev.timestamp_ms == 888);
    CHECK_FALSE(listener.PollEvent(ev));
}

TEST_CASE("LinuxHotkeyPortal does not overwrite Failed when session closes during Start") {
    class EarlyCloseBackend final : public IPortalBackend {
    public:
        int stop_calls = 0;
        bool IsAvailable() override { return true; }
        bool Start(const std::vector<PortalShortcutSpec>&,
                   Callbacks callbacks,
                   std::string& session_handle_out,
                   std::string&) override {
            callbacks.on_shortcut("ptt", true, 900);
            callbacks.on_session_closed(910);
            // Stray signal after close must be ignored.
            callbacks.on_shortcut("toggle", true, 920);
            session_handle_out = "/org/freedesktop/portal/desktop/session/1_42/early_close";
            return true;
        }
        void Stop() override { ++stop_calls; }
    };

    auto backend = std::make_unique<EarlyCloseBackend>();
    EarlyCloseBackend* raw = backend.get();
    std::vector<Binding> bindings = {
        MakeBinding(BindingRole::PushToTalk, {HotkeyBinding::kCtrl, HotkeyBinding::kWin}),
        MakeBinding(BindingRole::HandsFreeToggle, {HotkeyBinding::kAlt, HotkeyBinding::kSpace}),
    };
    LinuxHotkeyPortal listener(bindings, std::move(backend));
    CHECK_THROWS_AS(listener.Start(), std::runtime_error);
    CHECK(listener.Phase() == PortalShortcutState::Phase::Failed);
    CHECK(raw->stop_calls >= 1);

    EngineEvent ev;
    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::PttPress);
    CHECK(ev.timestamp_ms == 900);

    REQUIRE(listener.PollEvent(ev));
    CHECK(ev.type == EngineEventType::PttRelease);
    CHECK(ev.timestamp_ms == 910);
    CHECK_FALSE(listener.PollEvent(ev));
}

TEST_CASE("portal state machine refuses to overwrite Failed or Stopped via late responses") {
    PortalShortcutState state;
    state.BeginProbe();
    REQUIRE(state.OnVersionResult(1));
    REQUIRE(state.OnSessionClosed(100).has_value() == false);
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Failed);
    CHECK_FALSE(state.OnVersionResult(1));
    CHECK_FALSE(state.OnCreateSessionResponse(0, "/session/late"));
    CHECK_FALSE(state.OnBindShortcutsResponse(0));
    CHECK(state.GetPhase() == PortalShortcutState::Phase::Failed);
}
