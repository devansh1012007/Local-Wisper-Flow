#pragma once

// `local-wisper-flow --trigger toggle|cancel|paste-last|retry` (P2-7,
// FR-05 fallback 3): a Unix-socket control channel in $XDG_RUNTIME_DIR
// (falling back to the per-user data dir), mode 0600, that hands Wayland
// desktop shortcuts (and any launcher key) a way to drive the daemon
// without a global hotkey. The daemon side is polled from its existing
// single-threaded main loop (PollCommand) - no new engine-thread surfaces;
// the client side is a short-lived connect/send/read. Peers are verified
// with SO_PEERCRED and any other uid is refused, on top of the 0600 socket
// mode. Issue #53 added `retry`: re-run transcription of the last failed
// dictation's held audio through the current provider and inject it.
// Issue #81 added `learn-hotkey`: ask the daemon to start X11 learn mode.
// Issue #85 added an OPTIONAL argument to two commands - `learn-hotkey
// <chord key>` names the setting the captured chord is saved under
// (os/LinuxHotkeyRules.h kChordKeys; no argument means hotkey_ptt, #81's
// contract) and `test-hotkey <chord key>` runs the one-shot chord test.
// The argument is a second whitespace-separated token; a command that takes
// no argument, or a third token, is "err: unknown command" exactly like an
// unknown verb (a daemon built before #85 refuses `learn-hotkey <key>` that
// way, which the client reports as "daemon too old").
// `test-hotkey` is answered SYNCHRONOUSLY (Resolver below) instead of being
// queued: its reply is the fixed vocabulary in os/LinuxHotkeyRules.h.
// Issue #88 added `ping`: a read-only health probe the Server answers itself
// with "ok: pong[ <status>]" (SetStatusProvider below) - synchronously like
// a Resolver reply, but never offered to the Resolver and never queued.
// The TUI is a separate process and cannot capture a chord itself - only
// the daemon owns the keyboard grab - so this is how the settings TUI's
// "Capture Hotkey" row reaches the listener (the learned chord comes back
// through the learn.status file and config.json, which the daemon writes).
//
// Wire format and compatibility: a command is ONE CASE-SENSITIVE TEXT LINE
// (CommandName [+ " " + argument] + "\n"), never a numeric enum, so a new
// command is purely additive. A daemon that does not know a token answers
// "err: unknown command" and queues nothing - which is exactly how a pre-#81
// daemon answers "learn-hotkey" (LearnHotkeyRefusalReason turns that into the
// "daemon too old" reason the TUI shows), and how this daemon answers a
// command from a future client. Neither side crashes or blocks.
//
// Queue semantics (R15-1): every accepted command line enters an internal
// queue and is acked "ok: queued" only when it actually did - a full queue
// answers "err: busy". PollCommand drains ONE command per call, so a burst
// is served over successive main-loop ticks instead of overwriting itself.
// Every connection keeps its own partial-line buffer (R15-2), so a
// half-sent line from one client can never contaminate another client's
// parse; connections are closed only after a full line, EOF, the 256-byte
// abuse guard, or the 2 s idle timeout (R29-3), and concurrent clients are
// capped (8) with an honest "err: busy" refusal.

#include <chrono>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <vector>

namespace lwf::cli::trigger {

// New commands are APPENDED: the text wire format makes the order an
// implementation detail, but a stable order keeps the enum diffable.
enum class Command { Toggle, Cancel, PasteLast, Retry, LearnHotkey, Ping, TestHotkey };

// A parsed command line: the verb and, for the two commands that take one
// (LearnHotkey, TestHotkey), the chord key. `argument` is empty otherwise.
struct Request {
    Command command = Command::Toggle;
    std::string argument;
};

// "toggle" / "cancel" / "paste-last" / "retry" / "learn-hotkey" / "ping" /
// "test-hotkey" (case-sensitive like every other CLI token); whitespace
// tolerated. Pure - pinned by tests.
std::optional<Command> ParseCommand(const std::string& text);
// The full line: ParseCommand of the first token, plus the optional second
// token as the argument (only LearnHotkey / TestHotkey accept one; the
// argument itself is not validated here - the daemon answers an unknown key
// with "err: unknown key"). Nullopt for anything else. Pure - pinned by tests.
std::optional<Request> ParseCommandLine(const std::string& text);
const char* CommandName(Command command);

// $XDG_RUNTIME_DIR/localwisperflow.sock, else <data dir>/localwisperflow.sock
// (never /tmp - same policy as the single-instance lock, P1-10). N-4: the
// runtime dir is honored only when it passes SingleInstance's ownership
// check (absolute path, a directory, owned by the effective user); anything
// else falls back like an unset variable.
std::string SocketPath();

// N-4 (2026-12-21 review): the trust contract SingleInstance applies to
// $XDG_RUNTIME_DIR (R12-2), factored pure so tests can pin the wrong-owner
// branch with a fabricated stat (a foreign-owned directory needs root to
// chown). `path` must be the exact string whose stat `st` carries: usable
// means an ABSOLUTE path to a DIRECTORY OWNED BY `uid_self`. A failed stat
// is not passed here - callers treat it as unusable directly.
bool RuntimeDirUsable(const std::string& path, const struct stat& st, uid_t uid_self);

class Server {
public:
    Server() = default;
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Binds + listens (unlinking any stale socket first) and chmods the
    // socket 0600. False (with a log line) when the path is unusable - the
    // daemon keeps running without the trigger surface rather than dying.
    bool Start();

    // Stops listening and unlinks the socket file.
    void Stop();

    // Issue #85: a synchronous reply hook. When set, every parsed line other
    // than `ping` (a fixed Server answer, below) is offered to it FIRST (on
    // the daemon main thread, inside PollCommand): a reply means the line is
    // answered with exactly that text and NOT queued; nullopt means the
    // normal "ok: <command> queued" path. The daemon installs it for
    // `test-hotkey`, whose reply (grab state / test progress) must be the
    // answer to the very request, not a later file.
    using Resolver = std::function<std::optional<std::string>(Command, const std::string&)>;
    void SetResolver(Resolver resolver);

    // Optional read-only readiness summary returned directly for `ping`
    // probes without queuing an engine event.
    void SetStatusProvider(std::function<std::string()> provider);

    // True when a queued command is ready; `out` receives it (one command
    // per call - a burst drains over successive calls, in order). Must run
    // on the daemon main thread (it drives the engine). Clients are answered
    // "ok: <command> queued" when their command actually entered the queue,
    // "err: busy" when the queue is full, "err: unknown command" for
    // unparseable lines. `ping` is answered immediately with
    // "ok: pong[ <status>]" and never enters the command queue.
    bool PollCommand(Command& out);
    // The same drain with the command's argument ("" for none).
    bool PollCommand(Command& out, std::string& argument);

private:
    // One connected `--trigger` client: its fd plus the partial line read so
    // far (R15-2) and its last-activity time for the idle reaper (R29-3).
    struct Client {
        int fd = -1;
        std::string pending;
        std::chrono::steady_clock::time_point last_active;
    };

    // One acked command waiting for its engine tick (R15-1).
    struct Queued {
        Command command = Command::Toggle;
        std::string argument;
    };

    int listen_fd_ = -1;
    std::vector<Client> clients_;
    std::deque<Queued> queue_;  // acked commands awaiting their engine tick
    Resolver resolver_;
    std::function<std::string()> status_provider_;
};

struct ClientResult {
    bool ok = false;        // connected, sent, and got an ok response
    std::string response;   // full reply line for the user
};

// Issue #81: the user-facing reason a LearnHotkey request did NOT start
// ("" when the daemon queued it, i.e. result.ok). An "err: unknown command"
// reply means the running daemon predates the command - reported as "daemon
// too old" instead of looking like a typo; every other reply (not
// reachable, busy, no reply) is already user-facing and passes through
// unchanged. Pure - pinned by tests.
std::string LearnHotkeyRefusalReason(const ClientResult& result);

// The `--trigger` client: connects to SocketPath() with a deadline, sends
// the command, reads the one-line reply. ok=false carries the reason.
ClientResult Send(Command command, int timeout_ms);
// Issue #85: the same with the command's argument ("learn-hotkey hotkey_cancel");
// an empty argument sends the bare command line.
ClientResult Send(Command command, const std::string& argument, int timeout_ms);

}  // namespace lwf::cli::trigger
