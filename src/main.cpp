/**
 * @file main.cpp
 * @brief zcp — Zero-Copy Pipe: entry point, CLI parsing, and orchestration.
 *
 * Usage:
 *   zcp <file> [port]
 *
 *   <file>   Path to the file to serve (required).
 *   [port]   TCP port to listen on (optional, default: 8080).
 *
 * Examples:
 *   zcp ~/Downloads/ubuntu.iso
 *   zcp /mnt/nas/backup.tar.gz 9090
 *
 * Exit codes:
 *   0 — Clean shutdown (Ctrl-C / SIGTERM).
 *   1 — Fatal error (bad arguments, file not found, port in use, etc.).
 *
 * Architecture summary:
 *
 *   ┌──────────┐   open/fstat   ┌──────────────┐
 *   │ main.cpp │ ─────────────▶ │ file_info.hpp │  (O_RDONLY | O_NOATIME)
 *   └──────────┘                └──────────────┘
 *        │
 *        │  new Server(port)
 *        ▼
 *   ┌──────────┐   accept()    ┌────────────┐
 *   │ server   │ ─────────────▶│ connection │  drain → headers → sendfile()
 *   └──────────┘               └────────────┘
 *
 * The critical path is:
 *   disk → page cache → DMA → NIC transmit buffer
 * Data never enters user-space RAM.
 */

#include <cstdlib>      // EXIT_SUCCESS, EXIT_FAILURE, atoi
#include <iostream>     // std::cout, std::cerr (startup banner only)
#include <stdexcept>    // std::runtime_error
#include <string>

#include "file_info.hpp"
#include "server.hpp"
#include "utils.hpp"

// ─────────────────────────────────────────────
//  Constants
// ─────────────────────────────────────────────

namespace {

constexpr int kDefaultPort = 8080;
constexpr int kMinPort     = 1;
constexpr int kMaxPort     = 65535;

// ─────────────────────────────────────────────
//  print_usage()
// ─────────────────────────────────────────────

/**
 * @brief Print a usage message to stderr and return EXIT_FAILURE.
 *
 * @param program_name argv[0] (the binary name as invoked).
 * @return Always EXIT_FAILURE so callers can `return print_usage(...)`.
 */
int print_usage(const char* program_name) {
    std::cerr
        << "\n"
        << "  zcp — Zero-Copy File Server\n"
        << "\n"
        << "  Usage:\n"
        << "    " << program_name << " <file> [port]\n"
        << "\n"
        << "  Arguments:\n"
        << "    <file>   Path to the file to serve (required).\n"
        << "    [port]   TCP port to listen on (default: " << kDefaultPort << ").\n"
        << "\n"
        << "  Examples:\n"
        << "    " << program_name << " ~/Downloads/ubuntu.iso\n"
        << "    " << program_name << " /mnt/data/backup.tar.gz 9090\n"
        << "\n"
        << "  Download on another machine:\n"
        << "    curl http://<your-ip>:<port>/ -o <filename>\n"
        << "    wget http://<your-ip>:<port>/\n"
        << "\n";
    return EXIT_FAILURE;
}

} // anonymous namespace

// ─────────────────────────────────────────────
//  main()
// ─────────────────────────────────────────────

int main(int argc, char* argv[]) {

    // ── 1. Validate argument count ───────────────────────────────────────────
    if (argc < 2 || argc > 3) {
        return print_usage(argv[0]);
    }

    const std::string file_path = argv[1];

    // ── 2. Parse optional port argument ─────────────────────────────────────
    int port = kDefaultPort;
    if (argc == 3) {
        // atoi() returns 0 for non-numeric input, which we catch via range check.
        port = std::atoi(argv[2]);
        if (port < kMinPort || port > kMaxPort) {
            std::cerr << "Error: port must be between "
                      << kMinPort << " and " << kMaxPort
                      << " (got: " << argv[2] << ")\n";
            return EXIT_FAILURE;
        }
    }

    // ── 3. Open the file and extract metadata ────────────────────────────────
    // open_file() throws std::runtime_error on failure, which we catch below
    // and convert to a clean error message + EXIT_FAILURE.
    zcp::FileInfo file;
    try {
        file = zcp::open_file(file_path);
    } catch (const std::runtime_error& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return EXIT_FAILURE;
    }

    // ── 4. Create the server and enter the accept() loop ─────────────────────
    try {
        zcp::Server server(port);
        server.run(file);     // Blocks until SIGINT / SIGTERM.
    } catch (const std::runtime_error& e) {
        std::cerr << "Fatal: " << e.what() << '\n';
        // Close the file descriptor before exiting.
        if (file.fd >= 0) { ::close(file.fd); }
        return EXIT_FAILURE;
    }

    // ── 5. Clean teardown ────────────────────────────────────────────────────
    if (file.fd >= 0) {
        ::close(file.fd);
    }

    return EXIT_SUCCESS;
}
