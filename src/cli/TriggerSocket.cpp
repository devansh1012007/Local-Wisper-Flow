#include "cli/TriggerSocket.h"

#include "core/Log.h"
#include "os/DataDir.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

namespace lwf::cli::trigger {
namespace {

// Deeper than the old 4 so a short burst of `--trigger` invocations does
// not stall connect() before the daemon's next 50 ms poll; the accepted
// client count itself is capped by kMaxClients below.
constexpr int kBacklog = 16;
// R29-3: idle connections must not accumulate fds in the daemon.
constexpr std::size_t kMaxClients = 8;
// R15-1: acks are honest - beyond this many queued commands the server
// answers "err: busy" instead of a queue it would silently drop from.
constexpr std::size_t kMaxQueued = 16;
// R29-3: a connection that sent nothing (or nothing complete) for this
// long is closed; the `--trigger` client exchanges one line in milliseconds.
constexpr auto kIdleTimeout = std::chrono::seconds(2);

bool SetNonBlocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

}  // namespace

std::optional<Command> ParseCommand(const std::string& text) {
    std::string trimmed = text;
    std::size_t start = 0;
    std::size_t end = trimmed.size();
    while (start < end && (trimmed[start] == ' ' || trimmed[start] == '\t' ||
                          trimmed[start] == '\n' || trimmed[start] == '\r')) {
        ++start;
    }
    while (end > start && (trimmed[end - 1] == '\n' || trimmed[end - 1] == '\r' ||
                           trimmed[end - 1] == ' ' || trimmed[end - 1] == '\t')) {
        --end;
    }
    trimmed = trimmed.substr(start, end - start);
    if (trimmed == "toggle") {
        return Command::Toggle;
    }
    if (trimmed == "cancel") {
        return Command::Cancel;
    }
    if (trimmed == "paste-last") {
        return Command::PasteLast;
    }
    // Issue #53: recover the last failed dictation without speaking again
    // (the engine holds its audio in memory; retry routes through the
    // currently configured provider).
    if (trimmed == "retry") {
        return Command::Retry;
    }
    // Issue #81: start X11 learn mode on the daemon - the settings TUI's
    // "Capture Hotkey" row and `--trigger learn-hotkey` both send this. The
    // daemon answers "ok: learn-hotkey queued" when it enters the queue; a
    // daemon built before the command answers "err: unknown command".
    if (trimmed == "learn-hotkey") {
        return Command::LearnHotkey;
    }
    // Issue #88: a read-only health probe answered by the Server itself
    // (never queued, never offered to the Resolver).
    if (trimmed == "ping") {
        return Command::Ping;
    }
    // Issue #85: the one-shot chord test - answered by the Server's
    // Resolver (synchronously, never queued) on a daemon that has one.
    if (trimmed == "test-hotkey") {
        return Command::TestHotkey;
    }
    return std::nullopt;
}

namespace {

// Issue #85: whether a command accepts the optional chord-key argument.
bool CommandTakesArgument(Command command) {
    return command == Command::LearnHotkey || command == Command::TestHotkey;
}

}  // namespace

std::optional<Request> ParseCommandLine(const std::string& text) {
    std::vector<std::string> tokens;
    std::size_t position = 0;
    while (position < text.size()) {
        while (position < text.size() && (text[position] == ' ' || text[position] == '\t' ||
                                          text[position] == '\n' || text[position] == '\r')) {
            ++position;
        }
        const std::size_t start = position;
        while (position < text.size() && text[position] != ' ' && text[position] != '\t' &&
               text[position] != '\n' && text[position] != '\r') {
            ++position;
        }
        if (position > start) {
            tokens.push_back(text.substr(start, position - start));
        }
    }
    if (tokens.empty() || tokens.size() > 2) {
        return std::nullopt;
    }
    const std::optional<Command> command = ParseCommand(tokens[0]);
    if (!command.has_value()) {
        return std::nullopt;
    }
    Request request;
    request.command = *command;
    if (tokens.size() == 2) {
        if (!CommandTakesArgument(*command)) {
            return std::nullopt;
        }
        request.argument = tokens[1];
    }
    return request;
}

const char* CommandName(Command command) {
    switch (command) {
        case Command::Toggle:
            return "toggle";
        case Command::Cancel:
            return "cancel";
        case Command::PasteLast:
            return "paste-last";
        case Command::Retry:
            return "retry";
        case Command::LearnHotkey:
            return "learn-hotkey";
        case Command::Ping:
            return "ping";
        case Command::TestHotkey:
            return "test-hotkey";
    }
    return "unknown";
}

std::string LearnHotkeyRefusalReason(const ClientResult& result) {
    if (result.ok) {
        return std::string();
    }
    // The server's exact refusal for a token ParseCommand does not know
    // (see PollCommand's ack): the only way a reachable same-uid daemon
    // says this to a client that just sent "learn-hotkey" is that it was
    // built before the command existed.
    if (result.response == "err: unknown command") {
        return "the running daemon is too old for hotkey capture "
               "(learn-hotkey) - restart it after upgrading";
    }
    return result.response;
}

// N-4 (2026-12-21 review): mirrors SingleInstance's ResolveLockDir check
// (R12-2) - stat() (not lstat: SingleInstance follows a symlinked runtime
// dir and so does this), directory mode, effective-user owner, absolute
// path. Keep in sync with lwf::cli::autostart::RuntimeDirUsable; the two
// cli modules share no header, so the twin is intentional.
bool RuntimeDirUsable(const std::string& path, const struct stat& st, uid_t uid_self) {
    return !path.empty() && path.front() == '/' && S_ISDIR(st.st_mode) &&
           st.st_uid == uid_self;
}

std::string SocketPath() {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (runtime != nullptr && *runtime != '\0') {
        const std::string runtime_dir(runtime);
        struct stat st {};
        // N-4 (2026-12-21 review): this derive site runs after
        // SingleInstance and must apply the same trust contract to
        // $XDG_RUNTIME_DIR, not inherit it blind - a root run under
        // `sudo -E` (or a planted foreign-owned dir) would otherwise put
        // the 0600 socket where the effective user holds no ownership.
        // Untrusted falls back to the data dir exactly like an unset
        // variable.
        // absolute path first, exactly like SingleInstance's ResolveLockDir.
        if (runtime_dir.front() == '/' && ::stat(runtime_dir.c_str(), &st) == 0 &&
            RuntimeDirUsable(runtime_dir, st, ::geteuid())) {
            return runtime_dir + "/localwisperflow.sock";
        }
        lwf::Log::Warning(
            "trigger socket: ignoring $XDG_RUNTIME_DIR (" + runtime_dir +
            "): not an absolute directory owned by this user; using the "
            "per-user data dir instead");
    }
    return GetDataDir() + "/localwisperflow.sock";
}

Server::~Server() {
    Stop();
}

bool Server::Start() {
    Stop();
    const std::string path = SocketPath();
    // SOCK_CLOEXEC (R13-3): the listening fd must not leak into injected
    // helper children (xdotool/wl-copy) - this TU is Linux-only, so the
    // extension is used directly like SO_PEERCRED below.
    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        lwf::Log::Warning(std::string("trigger socket: socket() failed: ") + std::strerror(errno));
        return false;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        lwf::Log::Warning("trigger socket: path too long (" + path + ")");
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    // A stale socket from a crashed daemon must not block the bind; only a
    // live one could - and a live daemon holds the single-instance lock, so
    // it can never reach this Start().
    ::unlink(path.c_str());
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        lwf::Log::Warning(std::string("trigger socket: bind failed on ") + path + ": " +
                          std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    ::chmod(path.c_str(), 0600);
    if (::listen(listen_fd_, kBacklog) != 0) {
        lwf::Log::Warning(std::string("trigger socket: listen failed: ") + std::strerror(errno));
        ::unlink(path.c_str());
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    if (!SetNonBlocking(listen_fd_)) {
        lwf::Log::Warning("trigger socket: could not set non-blocking mode");
        ::unlink(path.c_str());
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    lwf::Log::Info("trigger socket listening at " + path + " (mode 0600)");
    return true;
}

void Server::Stop() {
    for (const Client& client : clients_) {
        ::close(client.fd);
    }
    clients_.clear();
    queue_.clear();
    if (listen_fd_ >= 0) {
        const std::string path = SocketPath();
        ::close(listen_fd_);
        listen_fd_ = -1;
        // Only unlink what we own: compare against a fresh stat of the
        // inode we bound? bind() unlinked any stale file first, so the file
        // at this path is ours or gone.
        ::unlink(path.c_str());
    }
}

void Server::SetResolver(Resolver resolver) {
    resolver_ = std::move(resolver);
}

void Server::SetStatusProvider(std::function<std::string()> provider) {
    status_provider_ = std::move(provider);
}

bool Server::PollCommand(Command& out) {
    std::string argument;
    return PollCommand(out, argument);
}

bool Server::PollCommand(Command& out, std::string& argument) {
    if (listen_fd_ < 0) {
        return false;
    }
    const auto now = std::chrono::steady_clock::now();

    // Ack a parsed line for the client on fd: the command is queued and
    // acknowledged only when it actually entered the queue (R15-1).
    // `ping` is a read-only health probe answered directly so it never
    // mutates engine state or stalls behind a full command queue; it is a
    // fixed Server answer, so the Resolver never sees it. Issue #85: any
    // other line the Resolver answers is sent that reply and never queued.
    const auto ack = [this](int fd, const std::optional<Request>& parsed) {
        std::string reply;
        if (!parsed.has_value()) {
            reply = "err: unknown command\n";
        } else if (parsed->command == Command::Ping) {
            std::string summary;
            if (status_provider_) {
                summary = status_provider_();
                // INVARIANT: the trigger socket reply is strictly one line.
                for (char& ch : summary) {
                    if (ch == '\n' || ch == '\r') {
                        ch = ' ';
                    }
                }
            }
            reply = summary.empty() ? "ok: pong\n" : ("ok: pong " + summary + "\n");
        } else if (resolver_) {
            const std::optional<std::string> resolved = resolver_(parsed->command, parsed->argument);
            if (resolved.has_value()) {
                reply = *resolved + "\n";
            }
        }
        if (reply.empty()) {
            if (!parsed.has_value()) {
                reply = "err: unknown command\n";
            } else if (queue_.size() >= kMaxQueued) {
                reply = "err: busy\n";
            } else {
                queue_.push_back(Queued{parsed->command, parsed->argument});
                reply = "ok: " + std::string(CommandName(parsed->command)) + " queued\n";
            }
        }
        const ssize_t ignored = ::send(fd, reply.c_str(), reply.size(), MSG_NOSIGNAL);
        (void)ignored;
    };

    // Accept whatever is queued.
    for (;;) {
        // accept4 + SOCK_CLOEXEC (R13-3): accepted fds must not leak into
        // helper children either.
        const int fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        // R29-3: cap concurrent clients - idle connections must not
        // accumulate fds in the daemon.
        if (clients_.size() >= kMaxClients) {
            const char busy[] = "err: busy\n";
            const ssize_t ignored = ::send(fd, busy, sizeof(busy) - 1, MSG_NOSIGNAL);
            (void)ignored;
            ::close(fd);
            continue;
        }
        // SO_PEERCRED (FR-05): a socket file at 0600 already fences other
        // users, but a shared $XDG_RUNTIME_DIR misconfiguration must not
        // become a control channel - refuse foreign uids explicitly.
        // R15-3: fail CLOSED - credentials that cannot be read refuse the
        // connection instead of waving it through.
        ucred creds{};
        socklen_t len = sizeof(creds);
        if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &creds, &len) != 0) {
            lwf::Log::Warning(std::string("trigger socket: could not read peer credentials: ") +
                              std::strerror(errno) + " - connection refused");
            const char denied[] = "err: refused\n";
            const ssize_t ignored = ::send(fd, denied, sizeof(denied) - 1, MSG_NOSIGNAL);
            (void)ignored;
            ::close(fd);
            continue;
        }
        if (creds.uid != ::geteuid()) {
            lwf::Log::Warning("trigger socket: refused uid " + std::to_string(creds.uid));
            const char denied[] = "err: refused\n";
            const ssize_t ignored = ::send(fd, denied, sizeof(denied) - 1, MSG_NOSIGNAL);
            (void)ignored;
            ::close(fd);
            continue;
        }
        if (!SetNonBlocking(fd)) {
            ::close(fd);
            continue;
        }
        Client client;
        client.fd = fd;
        client.last_active = now;
        clients_.push_back(std::move(client));
    }

    // Read whatever arrived. Every client keeps its own partial-line
    // buffer (R15-2), so one client's half-sent line can never contaminate
    // another client's parse, and a connection survives across polls until
    // a full line, EOF or the abuse guard - never closed silently mid-line.
    for (std::size_t i = 0; i < clients_.size();) {
        Client& client = clients_[i];
        const auto drop = [this, &i]() {
            ::close(clients_[i].fd);
            clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(i));
        };
        char buffer[512];
        const ssize_t n = ::recv(client.fd, buffer, sizeof(buffer), 0);
        if (n > 0) {
            client.last_active = now;
            client.pending.append(buffer, static_cast<std::size_t>(n));
            // Serve every complete line in this chunk (R15-1: none of them
            // may overwrite another).
            for (;;) {
                const std::size_t newline = client.pending.find('\n');
                if (newline == std::string::npos) {
                    break;
                }
                const std::string line = client.pending.substr(0, newline);
                client.pending.erase(0, newline + 1);
                ack(client.fd, ParseCommandLine(line));
            }
            if (client.pending.size() > 256) {
                // Abuse guard: no newline within 256 bytes.
                const std::string reply = "err: malformed command\n";
                const ssize_t ignored =
                    ::send(client.fd, reply.c_str(), reply.size(), MSG_NOSIGNAL);
                (void)ignored;
                drop();
                continue;
            }
            ++i;  // keep the connection open for the rest of its line(s)
            continue;
        }
        if (n == 0) {
            // EOF: serve any final unterminated line, then close.
            if (client.pending.find_first_not_of(" \t\r\n") != std::string::npos) {
                ack(client.fd, ParseCommandLine(client.pending));
            }
            drop();
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            // No data yet: reap idle connections (R29-3), keep the rest.
            if (now - client.last_active > kIdleTimeout) {
                drop();
                continue;
            }
            ++i;
            continue;
        }
        if (errno != EINTR) {
            drop();
            continue;
        }
        ++i;
    }

    // Drain one queued command per call (R15-1): the engine action happens
    // in this call's caller, on this thread, in order.
    if (queue_.empty()) {
        return false;
    }
    out = queue_.front().command;
    argument = queue_.front().argument;
    queue_.pop_front();
    return true;
}

ClientResult Send(Command command, int timeout_ms) {
    return Send(command, std::string(), timeout_ms);
}

ClientResult Send(Command command, const std::string& argument, int timeout_ms) {
    ClientResult result;
    const std::string path = SocketPath();
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        result.response = std::string("socket() failed: ") + std::strerror(errno);
        return result;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        result.response = "socket path too long: " + path;
        return result;
    }
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (!SetNonBlocking(fd)) {
        ::close(fd);
        result.response = "could not set non-blocking mode";
        return result;
    }
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (errno != EINPROGRESS) {
            result.response = "daemon not reachable (" + path + "): " + std::strerror(errno);
            result.response += " - is the daemon running? (local-wisper-flow --daemon)";
            ::close(fd);
            return result;
        }
        pollfd pfd{fd, POLLOUT, 0};
        if (::poll(&pfd, 1, timeout_ms) != 1 || (pfd.revents & POLLOUT) == 0) {
            result.response = "connect timed out (" + path + ")";
            ::close(fd);
            return result;
        }
        int so_error = 0;
        socklen_t len = sizeof(so_error);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len) != 0 || so_error != 0) {
            result.response = "connect failed: " + std::string(std::strerror(so_error));
            ::close(fd);
            return result;
        }
    }
    std::string request = std::string(CommandName(command));
    if (!argument.empty()) {
        request += " " + argument;
    }
    request += "\n";
    std::size_t sent = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (sent < request.size()) {
        const ssize_t n = ::send(fd, request.data() + sent, request.size() - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                result.response = "send timed out";
                ::close(fd);
                return result;
            }
            pollfd pfd{fd, POLLOUT, 0};
            ::poll(&pfd, 1, 50);
            continue;
        }
        result.response = std::string("send failed: ") + std::strerror(errno);
        ::close(fd);
        return result;
    }
    // Read the one-line reply with the same deadline.
    std::string reply;
    for (;;) {
        char buffer[256];
        const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n > 0) {
            reply.append(buffer, static_cast<std::size_t>(n));
            if (reply.find('\n') != std::string::npos) {
                break;
            }
            continue;
        }
        if (n == 0) {
            break;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (std::chrono::steady_clock::now() >= deadline) {
                break;
            }
            pollfd pfd{fd, POLLIN, 0};
            ::poll(&pfd, 1, 50);
            continue;
        }
        if (errno != EINTR) {
            break;
        }
    }
    ::close(fd);
    while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) {
        reply.pop_back();
    }
    result.ok = reply.rfind("ok:", 0) == 0;
    result.response = reply.empty() ? "no reply from the daemon" : reply;
    return result;
}

}  // namespace lwf::cli::trigger
