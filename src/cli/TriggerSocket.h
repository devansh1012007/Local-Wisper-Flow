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
// The TUI is a separate process and cannot capture a chord itself - only
// the daemon owns the keyboard grab - so this is how the settings TUI's
// "Capture Hotkey" row reaches the listener (the learned chord comes back
// through config.json's hotkey_ptt, which the daemon writes and saves).
//
// Wire format and compatibility: a command is ONE CASE-SENSITIVE TEXT LINE
// (CommandName + "\n"), never a numeric enum, so a new command is purely
// additive. A daemon that does not know a token answers "err: unknown
// command" and queues nothing - which is exactly how a pre-#81 daemon
// answers "learn-hotkey" (LearnHotkeyRefusalReason turns that into the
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
//
// Issue #88 (part 1 of 2) added `status`: a query, not an engine action.
// The daemon answers it inline from its live objects (the status provider
// runs on the daemon main thread, inside PollCommand - the same thread that
// drives the engine, so nothing new needs to be thread-safe) with one line
// of fixed-vocabulary key=value pairs, see cli/DaemonStatus.h. It never
// enters the command queue. A daemon without a provider (one still
// starting, or any daemon predating the command) answers "err: unknown
// command", so doctor can tell a daemon too old to probe from a healthy
// one; old clients are unaffected because every other reply is unchanged.
//
// Issue #88 (part 2b) added the one-shot dictation's two lines, `e2e
// <seconds>` (arm) and `e2e` (poll), with the same inline shape: the arm
// provider runs on the daemon main thread, arms the test and posts the
// engine event that starts its session (never blocking - the engine's event
// queue is the same one the hotkey feeds), and the poll provider answers
// the test's fixed-vocabulary verdict (cli/E2eDictation.h). Neither line
// enters the command queue. Without providers both answer "err: unknown
// command" like every other command a daemon predates.
//
// Issue #88 (review round 3): a dry run leaves its content in the engine's
// last-result holders (the paste-last text and the #53 retry clip) until a
// real dictation replaces it. While the daemon's last-result gate (below)
// answers true, `paste-last` and `retry` are refused when their line is
// parsed - with the fixed reply kErrNoRecentDictation, never queued - so a
// client is never told "queued" for an action the daemon would drop. The
// daemon loop applies the same gate again when it posts a queued command
// (the state can change between the ack and the post) and to the hotkey.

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
enum class Command { Toggle, Cancel, PasteLast, Retry, LearnHotkey, Status };

// "toggle" / "cancel" / "paste-last" / "retry" / "learn-hotkey" / "status"
// (case-sensitive like every other CLI token); whitespace tolerated. Pure -
// pinned by tests.
std::optional<Command> ParseCommand(const std::string& text);
const char* CommandName(Command command);

// The reply a server gives a line it cannot parse. Shared with doctor,
// which reads it back as "this daemon predates the status probe".
inline constexpr char kErrUnknownCommand[] = "err: unknown command";
// Issue #88 (review round 3): the reply to `paste-last` / `retry` while the
// daemon's last-result holders hold a test dictation's content (or a test
// is in flight). Deliberately not "err: busy": that is the queue-full and
// the client-cap reply, which are two other situations.
inline constexpr char kErrNoRecentDictation[] = "err: no-recent-dictation";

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

    // Issue #88: the source of the `status` reply. Called on the daemon
    // main thread from inside PollCommand, once per `status` line, and it
    // must return ONE line with no newline - the daemon builds it from its
    // live objects with FormatDaemonStatus (cli/DaemonStatus.h), so the
    // fixed vocabulary is the only thing that ever reaches a client. Must
    // not block: it runs in the daemon's 50 ms loop. Without a provider the
    // server answers `status` exactly like a daemon that predates it.
    void SetStatusProvider(std::function<std::string()> provider);

    // Issue #88 (part 2b): the providers behind the one-shot dictation's
    // two lines (cli/E2eDictation.h). Both run on the daemon main thread
    // from inside PollCommand, once per line, and must return ONE line with
    // no newline built from the e2e vocabulary. `arm` receives the clamped
    // window and answers "ok: e2e armed" or an "err: <reason>" refusal; it
    // must not block (it arms the test and posts the engine event). `poll`
    // answers the test's verdict. Without providers the server answers both
    // lines exactly like a daemon that predates them.
    void SetE2eProviders(std::function<std::string(int)> arm, std::function<std::string()> poll);

    // Issue #88 (review round 3): the daemon's last-result gate. Called on
    // the daemon main thread from inside PollCommand, once per `paste-last`
    // or `retry` line (never for any other command), and must not block; it
    // only reads the one-shot's state. While it answers true for a command
    // that command is refused with kErrNoRecentDictation and never queued -
    // the engine's last-result holder it acts on holds a test dictation's
    // content, or a test is in flight. Without a gate both queue as before.
    void SetLastResultGate(std::function<bool(Command)> refused);

    // True when a queued command is ready; `out` receives it (one command
    // per call - a burst drains over successive calls, in order). Must run
    // on the daemon main thread (it drives the engine). Clients are answered
    // "ok: <command> queued" when their command actually entered the queue,
    // "err: busy" when the queue is full, "err: unknown command" for
    // unparseable lines, "err: no-recent-dictation" for `paste-last` /
    // `retry` while the last-result gate refuses them. A `status` line
    // (Issue #88) and the two `e2e` lines (Issue #88, part 2b) are answered
    // "ok: ..." straight from their providers and never queued, so they
    // never reach `out`. The engine action happens in this call's caller,
    // on this thread.
    bool PollCommand(Command& out);

private:
    // One connected `--trigger` client: its fd plus the partial line read so
    // far (R15-2) and its last-activity time for the idle reaper (R29-3).
    struct Client {
        int fd = -1;
        std::string pending;
        std::chrono::steady_clock::time_point last_active;
    };

    int listen_fd_ = -1;
    std::vector<Client> clients_;
    std::deque<Command> queue_;  // acked commands awaiting their engine tick
    std::function<std::string()> status_provider_;  // Issue #88; empty = no status
    std::function<std::string(int)> e2e_arm_;       // Issue #88 part 2b; empty = none
    std::function<std::string()> e2e_poll_;         // Issue #88 part 2b; empty = none
    std::function<bool(Command)> last_result_gate_;   // Issue #88 round 3; empty = none
};

struct ClientResult {
    bool ok = false;        // connected, sent, and got an ok response
    // Issue #88: true once the socket accepted the connection, so doctor can
    // tell "nothing is listening" (no daemon, or one under a different
    // $XDG_RUNTIME_DIR) from "a daemon answered something that is not a
    // status" - the two need different fixes.
    bool connected = false;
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

// Issue #88 (part 2b): the same client for a request line that is not a
// queued command - `request` is the exact line the server parses (what
// cli/e2e::FormatRequest builds), sent with one newline appended. Doctor
// uses it for the one-shot dictation's arm and poll.
ClientResult SendLine(const std::string& request, int timeout_ms);

}  // namespace lwf::cli::trigger
