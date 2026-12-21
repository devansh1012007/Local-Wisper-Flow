#pragma once

// `local-wisper-flow --trigger toggle|cancel|paste-last` (P2-7, FR-05
// fallback 3): a Unix-socket control channel in $XDG_RUNTIME_DIR (falling
// back to the per-user data dir), mode 0600, that hands Wayland desktop
// shortcuts (and any launcher key) a way to drive the daemon without a
// global hotkey. The daemon side is polled from its existing single-threaded
// main loop (PollCommand) - no new engine-thread surfaces; the client side
// is a short-lived connect/send/read. Peers are verified with SO_PEERCRED
// and any other uid is refused, on top of the 0600 socket mode.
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
#include <optional>
#include <string>
#include <vector>

namespace lwf::cli::trigger {

enum class Command { Toggle, Cancel, PasteLast };

// "toggle" / "cancel" / "paste-last" (case-sensitive like every other CLI
// token); whitespace tolerated. Pure - pinned by tests.
std::optional<Command> ParseCommand(const std::string& text);
const char* CommandName(Command command);

// $XDG_RUNTIME_DIR/localwisperflow.sock, else <data dir>/localwisperflow.sock
// (never /tmp - same policy as the single-instance lock, P1-10).
std::string SocketPath();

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

    // True when a queued command is ready; `out` receives it (one command
    // per call - a burst drains over successive calls, in order). Must run
    // on the daemon main thread (it drives the engine). Clients are answered
    // "ok: <command> queued" when their command actually entered the queue,
    // "err: busy" when the queue is full, "err: unknown command" for
    // unparseable lines. The engine action happens in this call's caller,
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
};

struct ClientResult {
    bool ok = false;        // connected, sent, and got an ok response
    std::string response;   // full reply line for the user
};

// The `--trigger` client: connects to SocketPath() with a deadline, sends
// the command, reads the one-line reply. ok=false carries the reason.
ClientResult Send(Command command, int timeout_ms);

}  // namespace lwf::cli::trigger
