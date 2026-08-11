/**
 * @file server.hpp
 * @brief Server — RAII TCP socket lifecycle and the main accept() loop.
 *
 * Owns the listening socket from creation to graceful teardown.
 * Registers SIGINT / SIGTERM handlers so Ctrl-C performs a clean shutdown
 * rather than leaving the port bound in TIME_WAIT.
 */

#pragma once

#include <string>
#include "file_info.hpp"

namespace zcp {

// ─────────────────────────────────────────────
//  Server
// ─────────────────────────────────────────────

/**
 * @brief Manages the TCP listener and drives the connection-accept loop.
 *
 * Lifecycle:
 *   1. Constructor — creates the socket, sets options, binds, and listens.
 *   2. run()       — enters the accept() loop, serving one client at a time.
 *   3. Destructor  — closes the listener socket.
 *
 * Signal handling:
 *   run() installs handlers for SIGINT and SIGTERM that set a volatile
 *   sig_atomic_t flag.  The accept() loop checks this flag on each iteration
 *   and exits cleanly when set.
 *
 * @note This class is not copyable or movable — it owns an OS resource.
 */
class Server {
public:
    /**
     * @brief Construct a Server bound to the given port.
     *
     * Steps:
     *   1. socket(AF_INET, SOCK_STREAM, 0)  — create a TCP/IPv4 socket.
     *   2. setsockopt(SO_REUSEADDR)          — allow immediate port reuse after restart.
     *   3. setsockopt(SO_SNDBUF, 256 KiB)   — give the kernel send-buffer headroom
     *                                          for large DMA bursts from sendfile().
     *   4. bind() to 0.0.0.0:[port]          — listen on all interfaces.
     *   5. listen(SOMAXCONN)                 — mark socket as passive.
     *
     * @param port TCP port to listen on (1–65535).
     * @throws std::runtime_error if any syscall fails.
     */
    explicit Server(int port);

    /** @brief Destructor: closes the listening socket. */
    ~Server();

    // Non-copyable, non-movable.
    Server(const Server&)            = delete;
    Server& operator=(const Server&) = delete;
    Server(Server&&)                 = delete;
    Server& operator=(Server&&)      = delete;

    /**
     * @brief Enter the main accept() loop and serve @p file to all clients.
     *
     * For each accepted client:
     *   1. Obtain the client's IP string via getpeername().
     *   2. Log the connection.
     *   3. Construct a Connection and run its drain → headers → payload sequence.
     *   4. Log completion and transfer statistics.
     *   5. Destruction of Connection closes the client socket.
     *   6. Repeat until a SIGINT/SIGTERM is received.
     *
     * The file descriptor in @p file is reused across connections — only the
     * per-connection `offset` variable inside send_file_payload() is reset,
     * which costs nothing compared to a full open() + fstat() per client.
     *
     * @param file Populated FileInfo (fd must remain open for the lifetime of run()).
     */
    void run(const FileInfo& file);

private:
    int  listen_fd_;  ///< The TCP listener socket descriptor.
    int  port_;       ///< Port number (stored for the startup log message).
};

} // namespace zcp
