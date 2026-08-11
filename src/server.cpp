/**
 * @file server.cpp
 * @brief Implementation of Server — TCP socket setup and accept() loop.
 */

#include "server.hpp"
#include "connection.hpp"
#include "utils.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>      // signal(), SIGINT, SIGTERM
#include <cstring>      // strerror
#include <stdexcept>
#include <string>

#include <arpa/inet.h>          // inet_ntoa()
#include <netinet/in.h>         // sockaddr_in, INADDR_ANY
#include <netinet/tcp.h>        // TCP_NODELAY
#include <sys/socket.h>         // socket(), setsockopt(), bind(), listen(), accept()
#include <unistd.h>             // close()

namespace zcp {

// ─────────────────────────────────────────────
//  Signal handling
// ─────────────────────────────────────────────

/**
 * @brief Volatile flag set by the SIGINT/SIGTERM handler.
 *
 * Using volatile sig_atomic_t is the only type guaranteed to be safely
 * readable/writable from both a signal handler and normal code paths
 * (C11 §7.14.1.1 / POSIX.1-2017).
 *
 * We use a namespace-scope variable rather than a global so it is
 * scoped to this translation unit.
 */
static volatile sig_atomic_t g_shutdown_requested = 0;

/**
 * @brief Signal handler: set the shutdown flag and return immediately.
 *
 * Signal handlers must only call async-signal-safe functions (POSIX.1-2017
 * §2.4.3).  Assigning to sig_atomic_t is safe; printf/cout is NOT.
 *
 * @param signum The signal number received (SIGINT or SIGTERM).
 */
static void handle_signal(int /*signum*/) {
    g_shutdown_requested = 1;
}

// ─────────────────────────────────────────────
//  Constructor
// ─────────────────────────────────────────────

Server::Server(int port) : listen_fd_(-1), port_(port) {

    // ── 1. Create TCP socket ─────────────────────────────────────────────────
    // AF_INET     — IPv4 address family.
    // SOCK_STREAM — reliable, connection-oriented byte stream (TCP).
    // 0           — kernel picks the appropriate protocol (TCP).
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        throw std::runtime_error("socket(): " + std::string(::strerror(errno)));
    }

    // ── 2. SO_REUSEADDR ─────────────────────────────────────────────────────
    // Without this option, restarting zcp within ~60 seconds of the previous
    // invocation fails with EADDRINUSE because the old port is in TIME_WAIT.
    // SO_REUSEADDR allows the bind() to succeed immediately.
    {
        const int opt = 1;
        if (::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) != 0) {
            const int err = errno;
            ::close(listen_fd_);
            throw std::runtime_error("setsockopt(SO_REUSEADDR): " + std::string(::strerror(err)));
        }
    }

    // ── 3. SO_SNDBUF — tune the socket send buffer ───────────────────────────
    // The kernel default is typically 87 KiB on Linux.  Raising it to 256 KiB
    // gives sendfile() more headroom to batch large DMA transfers, which can
    // measurably improve throughput on a Gigabit LAN.
    // Failure is non-fatal — the kernel may silently clamp the value.
    {
        const int sndbuf = 256 * 1024;  // 256 KiB
        if (::setsockopt(listen_fd_, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)) != 0) {
            log(LogLevel::WARN, "setsockopt(SO_SNDBUF): " + std::string(::strerror(errno))
                + " (non-fatal)");
        }
    }

    // ── 4. Bind to 0.0.0.0:[port] ───────────────────────────────────────────
    // INADDR_ANY (0.0.0.0) means the socket will accept connections on every
    // network interface — Ethernet, Wi-Fi, VPN, etc.
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    // htons() converts the port from host byte order to network byte order
    // (big-endian), as required by the TCP/IP specification.
    addr.sin_port        = htons(static_cast<uint16_t>(port));

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        const int err = errno;
        ::close(listen_fd_);
        throw std::runtime_error("bind() on port " + std::to_string(port)
            + ": " + ::strerror(err));
    }

    // ── 5. listen() — mark as passive socket ────────────────────────────────
    // SOMAXCONN instructs the kernel to use the system maximum for the
    // connection backlog queue (typically 128 or 4096 depending on distro).
    // Even though we are single-threaded, a non-zero backlog allows the kernel
    // to complete the TCP three-way handshake for queued clients while we are
    // busy sending a file to the current client.
    if (::listen(listen_fd_, SOMAXCONN) != 0) {
        const int err = errno;
        ::close(listen_fd_);
        throw std::runtime_error("listen(): " + std::string(::strerror(err)));
    }
}

// ─────────────────────────────────────────────
//  Destructor
// ─────────────────────────────────────────────

Server::~Server() {
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

// ─────────────────────────────────────────────
//  run()
// ─────────────────────────────────────────────

void Server::run(const FileInfo& file) {

    // ── Install signal handlers ──────────────────────────────────────────────
    // SIGINT  — sent by Ctrl-C in the terminal.
    // SIGTERM — sent by kill(1) or systemd stop commands.
    ::signal(SIGINT,  handle_signal);
    ::signal(SIGTERM, handle_signal);

    // ── SIGPIPE — ignore ─────────────────────────────────────────────────────
    // By default, writing to a socket whose peer has closed triggers SIGPIPE,
    // which terminates the process.  We prefer to handle this as a return value
    // (EPIPE from sendfile/send) so we can log it and move on to the next client.
    ::signal(SIGPIPE, SIG_IGN);

    // ── Startup log ──────────────────────────────────────────────────────────
    const std::string lan_ip = get_local_ip();
    log(LogLevel::INFO,
        "Serving \"" + file.name + "\" (" + format_bytes(file.size) + ")"
        " on http://" + lan_ip + ":" + std::to_string(port_) + "/");
    log(LogLevel::INFO,
        "  curl http://" + lan_ip + ":" + std::to_string(port_) + "/ -o " + file.name);
    log(LogLevel::INFO, "Press Ctrl-C to stop.");

    // ── Accept loop ──────────────────────────────────────────────────────────
    while (g_shutdown_requested == 0) {

        sockaddr_in client_addr{};
        socklen_t   client_len = sizeof(client_addr);

        // accept() blocks until a client completes the TCP handshake.
        // When SIGINT arrives, it will be interrupted with EINTR.
        const int client_fd = ::accept(
            listen_fd_,
            reinterpret_cast<sockaddr*>(&client_addr),
            &client_len
        );

        if (client_fd < 0) {
            if (errno == EINTR) {
                // Interrupted by our signal handler — check g_shutdown_requested.
                continue;
            }
            log_errno(LogLevel::ERROR, "accept() failed", errno);
            continue;  // Non-fatal: try accepting the next client.
        }

        // Derive a human-readable string for the client's IP address.
        const std::string client_ip = ::inet_ntoa(client_addr.sin_addr);

        log(LogLevel::INFO, "Connection from " + client_ip);

        // ── Per-client transfer ───────────────────────────────────────────────
        // Connection is RAII: its destructor closes client_fd unconditionally.
        const auto t_start = std::chrono::steady_clock::now();

        {
            Connection conn(client_fd, client_ip);

            const bool ok =
                conn.drain_request()           &&
                conn.send_response_headers(file) &&
                conn.send_file_payload(file);

            if (ok) {
                const auto t_end  = std::chrono::steady_clock::now();
                const double secs = std::chrono::duration<double>(t_end - t_start).count();
                const double mbps = (secs > 0.0)
                    ? (static_cast<double>(file.size) / (1024.0 * 1024.0)) / secs
                    : 0.0;

                // Format: "Transfer complete — 1.23 GiB in 4.56 s (789.00 MB/s)"
                std::ostringstream oss;
                oss << std::fixed;
                oss.precision(2);
                oss << "Transfer complete — "
                    << format_bytes(file.size)
                    << " in " << secs << " s"
                    << " (" << mbps << " MB/s)";
                log(LogLevel::INFO, oss.str());
            }
        }
        // client_fd closed here by ~Connection()
    }

    log(LogLevel::INFO, "Shutdown requested — stopping.");
}

} // namespace zcp
