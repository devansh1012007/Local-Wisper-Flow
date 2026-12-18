#pragma once

// `local-wisper-flow --trigger toggle|cancel|paste-last` (P2-7, FR-05
// fallback 3): a Unix-socket control channel in $XDG_RUNTIME_DIR (falling
// back to the per-user data dir), mode 0600, that hands Wayland desktop
// shortcuts (and any launcher key) a way to drive the daemon without a
// global hotkey. The daemon side is polled from its existing single-threaded
// main loop (PollCommand) - no new engine-thread surfaces; the client side
// is a short-lived connect/send/read. Peers are verified with SO_PEERCRED
// and any other uid is refused, on top of the 0600 socket mode.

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

    // True when a pending command line arrived; `out` receives it. Must run
    // on the daemon main thread (it drives the engine). Answers the client
    // with "ok: queued" - the engine action itself happens in this call's
    // caller, on this thread.
    bool PollCommand(Command& out);

private:
    int listen_fd_ = -1;
    std::vector<int> clients_;
};

struct ClientResult {
    bool ok = false;        // connected, sent, and got an ok response
    std::string response;   // full reply line for the user
};

// The `--trigger` client: connects to SocketPath() with a deadline, sends
// the command, reads the one-line reply. ok=false carries the reason.
ClientResult Send(Command command, int timeout_ms);

}  // namespace lwf::cli::trigger
