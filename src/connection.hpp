/**
 * @file connection.hpp
 * @brief Connection — RAII HTTP client connection handler.
 *
 * One Connection object is created per accepted client socket.
 * It manages the full lifecycle of a single HTTP/1.1 GET transaction:
 *
 *   drain_request()        — consume the incoming HTTP request headers
 *   send_response_headers()— emit HTTP/1.1 200 OK + Content-* headers
 *   send_file_payload()    — zero-copy transfer via sendfile()
 *
 * The client socket fd is closed in the destructor (RAII), so even if an
 * error is thrown mid-transfer the descriptor is never leaked.
 */

#pragma once

#include <string>
#include "file_info.hpp"

namespace zcp {

// ─────────────────────────────────────────────
//  Connection
// ─────────────────────────────────────────────

/**
 * @brief Handles a single client connection from HTTP handshake to EOF.
 *
 * Usage:
 * @code
 *   Connection conn(client_fd, client_ip);
 *   if (conn.drain_request() &&
 *       conn.send_response_headers(file) &&
 *       conn.send_file_payload(file)) {
 *       // transfer complete
 *   }
 * @endcode
 *
 * The destructor always closes the socket, whether or not the transfer succeeded.
 */
class Connection {
public:
    /**
     * @brief Construct a Connection taking ownership of @p client_fd.
     *
     * @param client_fd  Accepted TCP socket descriptor (will be closed on destruction).
     * @param client_ip  Dotted-decimal string of the remote IP (for logging only).
     */
    Connection(int client_fd, const std::string& client_ip);

    /** @brief Destructor: closes the client socket unconditionally. */
    ~Connection();

    // Non-copyable, non-movable — socket ownership is exclusive.
    Connection(const Connection&)            = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&&)                 = delete;
    Connection& operator=(Connection&&)      = delete;

    /**
     * @brief Read and discard the incoming HTTP request until \r\n\r\n.
     *
     * We don't need to parse the request — zcp serves exactly one file
     * regardless of the URL path.  We just need to consume the headers so
     * the client is ready to receive our response.
     *
     * Uses a fixed 4096-byte stack buffer; no heap allocation.
     * Handles partial recv() calls and the EINTR signal-interrupt case.
     *
     * @return true on success, false if the client disconnected or recv() failed.
     */
    bool drain_request();

    /**
     * @brief Send the HTTP/1.1 200 OK response headers.
     *
     * Emits:
     * @code
     *   HTTP/1.1 200 OK\r\n
     *   Content-Type: <mime>\r\n
     *   Content-Length: <size>\r\n
     *   Connection: close\r\n
     *   \r\n
     * @endcode
     *
     * The entire header string is sent in a single send() call with MSG_MORE
     * so the kernel coalesces it with the first segment of the file payload.
     *
     * @param file Populated FileInfo struct.
     * @return true on success, false if send() failed.
     */
    bool send_response_headers(const FileInfo& file);

    /**
     * @brief Transfer the file payload using the zero-copy sendfile() syscall.
     *
     * sendfile() instructs the kernel to move data directly from the file's
     * page-cache to the socket's send buffer via DMA, bypassing user-space
     * entirely.  This means:
     *   - Zero memory copies between kernel and user space.
     *   - Minimal CPU usage (no memcpy, no context-switch data path).
     *   - Flat RAM usage regardless of file size.
     *
     * The function loops until all bytes are sent, handling:
     *   - Partial sends (sendfile returns fewer bytes than requested).
     *   - EAGAIN / EWOULDBLOCK (socket send buffer full — yield and retry).
     *   - EINTR (interrupted by signal — retry immediately).
     *   - Hard errors (EPIPE, ECONNRESET — client disconnected; logged + abort).
     *
     * @param file Populated FileInfo struct (fd must be open).
     * @return true if all bytes were delivered, false on client-side abort.
     */
    bool send_file_payload(const FileInfo& file);

private:
    int         fd_;         ///< Accepted client socket descriptor.
    std::string client_ip_;  ///< Remote IP string, for log messages.
};

} // namespace zcp
