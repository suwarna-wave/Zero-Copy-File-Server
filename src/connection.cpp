/**
 * @file connection.cpp
 * @brief Implementation of Connection — HTTP handshake + zero-copy sendfile() loop.
 */

#include "connection.hpp"
#include "utils.hpp"

#include <cerrno>
#include <cstring>          // strerror
#include <sstream>
#include <string>
#include <string_view>

#include <netinet/in.h>
#include <netinet/tcp.h>    // TCP_CORK
#include <sys/sendfile.h>   // sendfile()
#include <sys/socket.h>     // send(), recv(), MSG_MORE
#include <unistd.h>         // close()

namespace zcp {

// ─────────────────────────────────────────────
//  TCP_CORK helper
// ─────────────────────────────────────────────

/**
 * @brief Set or clear TCP_CORK on a socket.
 *
 * TCP_CORK suppresses sending of partial TCP segments.  While corked, the
 * kernel accumulates data in the send buffer and only flushes when either:
 *   (a) TCP_CORK is cleared, or
 *   (b) the MSS (maximum segment size, typically ~1460 B) is reached.
 *
 * Strategy used here:
 *   1. Cork before send_response_headers()  → headers sit in the send buffer.
 *   2. Uncork after sendfile() starts       → kernel sends headers + first file
 *      chunk as one large burst, eliminating a round-trip.
 *
 * NOTE: MSG_MORE on send() achieves a similar effect for a single send() call,
 * but TCP_CORK persists across multiple syscalls, which is what we need here
 * since the header send() and the first sendfile() are separate calls.
 *
 * Failure to set TCP_CORK is non-fatal — the transfer still works correctly.
 */
static void set_tcp_cork(int fd, bool enable) {
    const int val = enable ? 1 : 0;
    if (::setsockopt(fd, IPPROTO_TCP, TCP_CORK, &val, sizeof(val)) != 0) {
        // Non-fatal — log at WARN and continue.
        log(LogLevel::WARN, "setsockopt(TCP_CORK): " + std::string(::strerror(errno)));
    }
}

// ─────────────────────────────────────────────
//  Constructor / Destructor
// ─────────────────────────────────────────────

Connection::Connection(int client_fd, const std::string& client_ip)
    : fd_(client_fd), client_ip_(client_ip) {}

Connection::~Connection() {
    // Always close the socket, even if an error occurred mid-transfer.
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

// ─────────────────────────────────────────────
//  drain_request()
// ─────────────────────────────────────────────

bool Connection::drain_request() {
    // Fixed 4096-byte stack buffer — no heap allocation.
    // We accumulate received bytes in a sliding window and scan for the
    // HTTP header terminator "\r\n\r\n".
    char buf[4096];
    std::string accumulated;
    // Reserve just enough to avoid any reallocation for typical requests.
    accumulated.reserve(512);

    while (true) {
        // recv() — read available bytes from the socket.
        // Flags = 0: blocking recv, no special options needed.
        const ssize_t n = ::recv(fd_, buf, sizeof(buf), 0);

        if (n == 0) {
            // Peer performed orderly shutdown before sending headers.
            log(LogLevel::WARN, client_ip_ + " — client closed connection before sending request");
            return false;
        }

        if (n < 0) {
            if (errno == EINTR) {
                // Interrupted by a signal (e.g. SIGCHLD); retry immediately.
                continue;
            }
            log_errno(LogLevel::ERROR, client_ip_ + " — recv() failed", errno);
            return false;
        }

        accumulated.append(buf, static_cast<std::size_t>(n));

        // Search for the blank line that separates HTTP headers from body.
        // HTTP/1.1 spec (RFC 7230) mandates CRLF line endings: "\r\n\r\n".
        if (accumulated.find("\r\n\r\n") != std::string::npos) {
            break;  // Full request headers received.
        }

        // Guard against abnormally large or malformed requests (e.g. DoS probe).
        constexpr std::size_t kMaxRequestSize = 64 * 1024;  // 64 KiB
        if (accumulated.size() > kMaxRequestSize) {
            log(LogLevel::WARN, client_ip_ + " — oversized request; dropping client");
            return false;
        }
    }

    return true;
}

// ─────────────────────────────────────────────
//  send_response_headers()
// ─────────────────────────────────────────────

bool Connection::send_response_headers(const FileInfo& file) {
    // Build the complete HTTP/1.1 response header string.
    // Using std::ostringstream rather than string concatenation for clarity;
    // this is constructed once per request and immediately sent.
    std::ostringstream oss;
    oss << "HTTP/1.1 200 OK\r\n"
        << "Content-Type: "   << file.mime_type        << "\r\n"
        << "Content-Length: " << file.size              << "\r\n"
        << "Connection: close\r\n"
        // X-Transfer-Method is a custom informational header — purely for
        // diagnostic purposes so clients can confirm zero-copy is in use.
        << "X-Transfer-Method: sendfile\r\n"
        << "\r\n";  // Blank line marks end of headers (RFC 7230 §3).

    const std::string header = oss.str();

    // Cork the socket so headers and the first file chunk leave in one burst.
    set_tcp_cork(fd_, true);

    // Send the entire header in one system call.
    // MSG_MORE is a belt-and-suspenders hint alongside TCP_CORK: it tells the
    // kernel there is more data coming, reinforcing the coalescing behaviour.
    const ssize_t sent = ::send(fd_, header.data(), header.size(), MSG_MORE);
    if (sent < 0 || static_cast<std::size_t>(sent) != header.size()) {
        log_errno(LogLevel::ERROR, client_ip_ + " — failed to send response headers", errno);
        set_tcp_cork(fd_, false);  // Uncork to flush any partial data.
        return false;
    }

    return true;
}

// ─────────────────────────────────────────────
//  send_file_payload()
// ─────────────────────────────────────────────

bool Connection::send_file_payload(const FileInfo& file) {
    // ── Zero-Copy sendfile() Loop ────────────────────────────────────────────
    //
    // sendfile(out_fd, in_fd, &offset, count) instructs the OS kernel to
    // transfer `count` bytes from `in_fd` (starting at `offset`) directly to
    // `out_fd` using Direct Memory Access (DMA), without ever copying the data
    // into user-space buffers.
    //
    // The kernel:
    //   1. Maps the file pages into the page cache (if not already present).
    //   2. Passes a reference (not a copy) to the network subsystem via DMA.
    //   3. Returns the number of bytes actually queued to the socket.
    //
    // We loop because sendfile() may transfer fewer bytes than requested when:
    //   - The socket send-buffer is full (EAGAIN on non-blocking, or partial on blocking).
    //   - A signal interrupted the call (EINTR).
    //   - The file spans many pages and the kernel chose to batch them.
    //
    // The `offset` parameter is updated by the kernel after each call, so we
    // don't need to compute it ourselves — we only track `remaining`.

    off_t  offset    = 0;           // Starting byte in the file; kernel advances this.
    off_t  remaining = file.size;   // Bytes left to transfer.

    // Maximum bytes to request per sendfile() call.
    // 512 MiB is a practical upper bound; the kernel will fragment as needed.
    constexpr off_t kChunkSize = 512LL * 1024 * 1024;  // 512 MiB

    while (remaining > 0) {
        const off_t to_send = (remaining < kChunkSize) ? remaining : kChunkSize;

        const ssize_t sent = ::sendfile(fd_, file.fd, &offset, static_cast<size_t>(to_send));

        if (sent > 0) {
            // Partial or full success — advance accounting.
            remaining -= sent;

            if (remaining == 0) {
                // All bytes delivered.  Uncork the socket to flush any held segments.
                set_tcp_cork(fd_, false);
            }
            continue;
        }

        if (sent == 0) {
            // sendfile() returned 0 — unusual; treat as unexpected EOF on the source fd.
            log(LogLevel::WARN, client_ip_ + " — sendfile() returned 0 unexpectedly");
            set_tcp_cork(fd_, false);
            return false;
        }

        // sent < 0 — error path.
        const int err = errno;

        if (err == EINTR) {
            // Interrupted by a signal (e.g. SIGHUP, SIGCHLD).  Safe to retry.
            continue;
        }

        if (err == EAGAIN || err == EWOULDBLOCK) {
            // Socket send-buffer is momentarily full.
            // On a blocking socket this should not normally occur, but we handle
            // it defensively.  A short busy-spin is acceptable here because we
            // expect the buffer to drain within microseconds on a LAN.
            continue;
        }

        // EPIPE / ECONNRESET — client closed the connection mid-transfer.
        // This is normal (e.g. the user pressed Cancel in a browser).
        // Log at WARN (not ERROR) and abort cleanly.
        if (err == EPIPE || err == ECONNRESET) {
            log(LogLevel::WARN, client_ip_ + " — client disconnected mid-transfer ("
                + std::string(::strerror(err)) + ")");
            set_tcp_cork(fd_, false);
            return false;
        }

        // Any other error is unexpected and fatal for this connection.
        log_errno(LogLevel::ERROR, client_ip_ + " — sendfile() failed", err);
        set_tcp_cork(fd_, false);
        return false;
    }

    return true;
}

} // namespace zcp
