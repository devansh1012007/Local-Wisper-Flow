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

constexpr int kBacklog = 4;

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
    return std::nullopt;
}

const char* CommandName(Command command) {
    switch (command) {
        case Command::Toggle:
            return "toggle";
        case Command::Cancel:
            return "cancel";
        case Command::PasteLast:
            return "paste-last";
    }
    return "unknown";
}

std::string SocketPath() {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (runtime != nullptr && *runtime != '\0') {
        return std::string(runtime) + "/localwisperflow.sock";
    }
    return GetDataDir() + "/localwisperflow.sock";
}

Server::~Server() {
    Stop();
}

bool Server::Start() {
    Stop();
    const std::string path = SocketPath();
    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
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
    for (const int fd : clients_) {
        ::close(fd);
    }
    clients_.clear();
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

bool Server::PollCommand(Command& out) {
    if (listen_fd_ < 0) {
        return false;
    }
    // Accept whatever is queued.
    for (;;) {
        const int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        // SO_PEERCRED (FR-05): a socket file at 0600 already fences other
        // users, but a shared $XDG_RUNTIME_DIR misconfiguration must not
        // become a control channel - refuse foreign uids explicitly.
        ucred creds{};
        socklen_t len = sizeof(creds);
        if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &creds, &len) == 0 &&
            creds.uid != ::geteuid()) {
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
        clients_.push_back(fd);
    }
    // Read one command per ready client; answer and close.
    bool got = false;
    std::string pending;
    for (std::size_t i = 0; i < clients_.size();) {
        char buffer[512];
        const ssize_t n = ::recv(clients_[i], buffer, sizeof(buffer), 0);
        if (n > 0) {
            pending.append(buffer, static_cast<std::size_t>(n));
            const std::size_t newline = pending.find('\n');
            if (newline != std::string::npos) {
                const std::optional<Command> parsed = ParseCommand(pending.substr(0, newline));
                if (parsed.has_value()) {
                    out = *parsed;
                    got = true;
                    const std::string reply = "ok: " + std::string(CommandName(*parsed)) + " queued\n";
                    const ssize_t ignored =
                        ::send(clients_[i], reply.c_str(), reply.size(), MSG_NOSIGNAL);
                    (void)ignored;
                } else {
                    const std::string reply = "err: unknown command\n";
                    const ssize_t ignored =
                        ::send(clients_[i], reply.c_str(), reply.size(), MSG_NOSIGNAL);
                    (void)ignored;
                }
                pending.clear();
            } else if (pending.size() > 256) {
                // Abuse guard: no newline within 256 bytes.
                const std::string reply = "err: malformed command\n";
                const ssize_t ignored = ::send(clients_[i], reply.c_str(), reply.size(), MSG_NOSIGNAL);
                (void)ignored;
                pending.clear();
                ::close(clients_[i]);
                clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            // Keep the client open for its reply read, but close after the
            // exchange: the protocol is one command per connection.
            ::shutdown(clients_[i], SHUT_RD);
            ::close(clients_[i]);
            clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (n == 0 || errno == EAGAIN || errno == EWOULDBLOCK) {
            // EAGAIN: no data yet - keep for the next pass; 0: closed.
            if (n == 0) {
                ::close(clients_[i]);
                clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
        } else if (errno != EINTR) {
            ::close(clients_[i]);
            clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
    return got;
}

ClientResult Send(Command command, int timeout_ms) {
    ClientResult result;
    const std::string path = SocketPath();
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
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
    const std::string request = std::string(CommandName(command)) + "\n";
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
