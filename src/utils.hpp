/**
 * @file utils.hpp
 * @brief Utility helpers: timestamped logging, human-readable sizes, LAN IP discovery.
 *
 * All functions are header-only (inline) so no separate compilation unit is needed.
 * Logging always goes to stderr to keep stdout clean for potential piping.
 *
 * Zero external dependencies — only POSIX / standard-library headers.
 */

#pragma once

#include <cerrno>
#include <chrono>
#include <cstring>      // strerror
#include <ctime>
#include <ifaddrs.h>    // getifaddrs — LAN IP discovery
#include <iomanip>
#include <iostream>
#include <netinet/in.h>
#include <arpa/inet.h>  // inet_ntoa
#include <sstream>
#include <string>

namespace zcp {

// ─────────────────────────────────────────────
//  Log level
// ─────────────────────────────────────────────

/**
 * @brief Severity levels for the logger.
 *
 * INFO  — normal operational messages (server start, connection accepted, transfer complete).
 * WARN  — recoverable anomalies (client disconnected early, partial send retry).
 * ERROR — fatal or dropped-connection errors (syscall failure, bad file descriptor).
 */
enum class LogLevel { INFO, WARN, ERROR };

// ─────────────────────────────────────────────
//  Logger
// ─────────────────────────────────────────────

/**
 * @brief Emit a timestamped log line to stderr.
 *
 * Format: [HH:MM:SS] [LEVEL] message
 *
 * @param level   Severity of the message.
 * @param message Free-form text describing the event.
 */
inline void log(LogLevel level, const std::string& message) {
    // Obtain wall-clock time for the timestamp prefix.
    const auto now  = std::chrono::system_clock::now();
    const auto now_t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
    ::localtime_r(&now_t, &tm_buf);   // thread-safe variant of localtime()

    const char* label = nullptr;
    switch (level) {
        case LogLevel::INFO:  label = "INFO "; break;
        case LogLevel::WARN:  label = "WARN "; break;
        case LogLevel::ERROR: label = "ERROR"; break;
    }

    std::cerr
        << '['
        << std::setfill('0') << std::setw(2) << tm_buf.tm_hour << ':'
        << std::setfill('0') << std::setw(2) << tm_buf.tm_min  << ':'
        << std::setfill('0') << std::setw(2) << tm_buf.tm_sec
        << "] [" << label << "] "
        << message
        << '\n';
}

/**
 * @brief Convenience overload: log an errno-annotated message.
 *
 * Appends ": <strerror description>" to the supplied message automatically.
 *
 * @param level   Severity of the message.
 * @param message Context describing which syscall failed.
 * @param err     The errno value captured immediately after the failing call.
 */
inline void log_errno(LogLevel level, const std::string& message, int err) {
    log(level, message + ": " + ::strerror(err));
}

// ─────────────────────────────────────────────
//  Human-readable size formatter
// ─────────────────────────────────────────────

/**
 * @brief Convert a byte count to a human-readable string (e.g. "1.23 GB").
 *
 * Uses 1024-based SI prefixes (KiB, MiB, GiB, TiB).
 * Falls back to plain bytes for values under 1 KiB.
 *
 * @param bytes Number of bytes.
 * @return Formatted string with two decimal places and unit suffix.
 */
inline std::string format_bytes(off_t bytes) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);

    constexpr double KiB = 1024.0;
    constexpr double MiB = 1024.0 * KiB;
    constexpr double GiB = 1024.0 * MiB;
    constexpr double TiB = 1024.0 * GiB;

    const double d = static_cast<double>(bytes);
    if (d >= TiB)       oss << (d / TiB) << " TiB";
    else if (d >= GiB)  oss << (d / GiB) << " GiB";
    else if (d >= MiB)  oss << (d / MiB) << " MiB";
    else if (d >= KiB)  oss << (d / KiB) << " KiB";
    else                oss << bytes     << " B";

    return oss.str();
}

// ─────────────────────────────────────────────
//  LAN IP discovery
// ─────────────────────────────────────────────

/**
 * @brief Discover the first non-loopback IPv4 address on the local machine.
 *
 * Uses POSIX getifaddrs() to enumerate network interfaces, skipping:
 *   - Loopback interfaces (127.x.x.x)
 *   - Non-IPv4 interfaces (AF_INET6, AF_PACKET, etc.)
 *   - Interfaces with no address
 *
 * Falls back to "0.0.0.0" if no suitable interface is found (e.g. no active LAN).
 *
 * @return LAN IPv4 address as a dotted-decimal string.
 */
inline std::string get_local_ip() {
    ifaddrs* ifaddr = nullptr;

    // getifaddrs() allocates a linked list; we must free it with freeifaddrs().
    if (::getifaddrs(&ifaddr) != 0) {
        return "0.0.0.0";
    }

    std::string result = "0.0.0.0";

    for (const ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
        // Skip interfaces without an address or non-IPv4 families.
        if (ifa->ifa_addr == nullptr || ifa->ifa_addr->sa_family != AF_INET) {
            continue;
        }

        // Reinterpret the generic sockaddr as an IPv4 sockaddr_in.
        const auto* sa = reinterpret_cast<const sockaddr_in*>(ifa->ifa_addr);

        // Skip the loopback address (127.0.0.1).
        if (sa->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
            continue;
        }

        // inet_ntoa() converts the 32-bit address to a dotted-decimal string.
        result = ::inet_ntoa(sa->sin_addr);
        break;  // Use the first matching interface.
    }

    ::freeifaddrs(ifaddr);
    return result;
}

} // namespace zcp
