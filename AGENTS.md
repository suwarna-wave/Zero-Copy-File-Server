# AGENTS.md: Zero-Copy File Server (zcp)

## 1. Project Vision & Ideation
**Name:** `zcp` (Zero-Copy Pipe)
**Mission:** Build a blazing-fast, minimalist CLI HTTP file server in C++ that streams large files over a local network at the physical speed limit of the hardware. 
**The Problem:** Standard file transfer tools (`scp`, `python -m http.server`) either encrypt data unnecessarily (wasting CPU) or buffer file reads into user-space RAM (wasting memory and causing context-switch overhead). 
**The Solution:** We are building a server that uses the Linux `sendfile()` system call. This instructs the OS kernel to pipe data directly from the disk (file descriptor) to the network interface (socket descriptor) via Direct Memory Access (DMA). 
**The Result:** A server capable of transferring 50GB+ files using less than 2MB of RAM, 0% GPU, and minimal CPU.

## 2. Technical Stack & Constraints
*   **Language:** C++17 (Minimal standard library usage; prefer POSIX C APIs for I/O).
*   **OS Target:** Linux (Uses POSIX sockets and `<sys/sendfile.h>`).
*   **Dependencies:** ZERO external dependencies. Standard library and OS headers only.
*   **Memory Footprint:** Strict constraint. Do NOT read the file into memory buffers (`std::vector`, `char[]`, etc.). `sendfile()` must do the heavy lifting.
*   **Client Compatibility:** The server must respond with a basic, valid HTTP/1.1 header so that standard tools like `curl`, `wget`, or any web browser can be used as the downloading client.

## 3. Core Architecture
The application will follow a synchronous, single-threaded execution model for simplicity and speed.

1.  **CLI Parsing:** Accept the file path and an optional port number from `argv`.
2.  **File System:** Use `open()` to get the file descriptor and `fstat()` to get the exact file size.
3.  **Network Setup:** 
    *   Create a TCP socket (`socket()`).
    *   Set `SO_REUSEADDR` to avoid port locking during rapid testing.
    *   Bind and listen on `0.0.0.0:[PORT]`.
4.  **Connection Loop:**
    *   `accept()` an incoming client connection.
    *   Read the incoming HTTP `GET` request (discard the specifics, just wait for the `\r\n\r\n` terminator).
    *   Write the HTTP response headers (Status 200, Content-Type, Content-Length).
    *   Call `sendfile()` in a loop until the exact `Content-Length` bytes are transferred.
    *   Close the client socket and wait for the next connection.

## 4. Implementation Steps for Codex / AI Agent

**Step 1: Setup and CLI Parsing**
*   Write the `main()` function to accept `argc` and `argv`.
*   Validate that a file path is provided.
*   Default the port to `8080` unless specified.
*   Verify the file exists and is readable.

**Step 2: File Metadata Extraction**
*   Use `#include <sys/stat.h>` and `#include <fcntl.h>`.
*   Open the file using `O_RDONLY`.
*   Extract the exact size in bytes using `stat` or `fstat`. We need this for the HTTP `Content-Length` header and the `sendfile()` offset.

**Step 3: Socket Initialization**
*   Use `<sys/socket.h>`, `<netinet/in.h>`, and `<unistd.h>`.
*   Initialize a `sockaddr_in` struct.
*   Bind the socket to `INADDR_ANY`.
*   Log to the console: `Serving [Filename] ([Size] bytes) on http://0.0.0.0:[Port]`

**Step 4: The HTTP Handshake**
*   When a client connects via `accept()`, read the socket until `\r\n\r\n` is detected to consume the HTTP request.
*   Construct a strictly formatted HTTP/1.1 header string:
    ```http
    HTTP/1.1 200 OK
    Content-Type: application/octet-stream
    Content-Length: [FILE_SIZE]
    Connection: close
    
    ```
*   Send this header string to the client socket using `send()`.

**Step 5: The Zero-Copy Payload**
*   Include `<sys/sendfile.h>`.
*   Implement a loop calling `sendfile(client_sock, file_fd, &offset, bytes_remaining)`.
*   Handle partial sends (where `sendfile` returns fewer bytes than requested) by advancing the offset and decrementing the remaining bytes.
*   Handle `EAGAIN` or `EINTR` gracefully if they occur.

**Step 6: Teardown**
*   Close the client socket.
*   Loop back to `accept()` the next client.

## 5. Strict Rules for Code Generation
1.  **NO Buffer Copying:** If you find yourself writing `read(file_fd, buffer, ...)` and `write(client_fd, buffer, ...)`, STOP. You must use `sendfile()`.
2.  **Error Handling:** Every system call (`socket`, `bind`, `open`, `fstat`, `sendfile`) must have its return value checked. If it fails, print a descriptive error using `strerror(errno)` and exit cleanly or drop the client.
3.  **Comments:** Add brief inline comments explaining the OS-level system calls for educational purposes.
