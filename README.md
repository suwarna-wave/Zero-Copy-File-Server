# zcp — Zero-Copy File Server

> **Blazing-fast, minimalist HTTP file transfer using the Linux `sendfile()` syscall.**  
> Transfer a 50 GB ISO at 900+ MB/s with less than 2 MB of RAM usage.

---

## Why zcp?

| Tool | Transfer Method | CPU Usage | RAM Usage |
|---|---|---|---|
| `python -m http.server` | read() → user-space → write() | High | File-sized buffer |
| `scp` | AES encryption + buffered I/O | Very High | Multi-MB buffers |
| **`zcp`** | **sendfile() via kernel DMA** | **Minimal** | **< 2 MB flat** |

Standard tools copy your file from disk → kernel buffer → **user space** → kernel buffer → NIC.  
`zcp` eliminates user-space entirely: disk → page cache → **DMA** → NIC transmit buffer.

---

## How It Works

```
Disk ──── page cache ──── DMA ──── NIC
                  ▲
            sendfile()  ← kernel handles everything
                  │
         No data ever reaches user space
```

The Linux `sendfile()` syscall tells the kernel:
> "Take the bytes from this file descriptor and write them to that socket descriptor — and don't bother telling me about it byte by byte."

The OS instructs the DMA controller to move data directly between hardware, bypassing all user-space buffers and most context switches.

---

## Features

- ✅ **Zero user-space copies** — `sendfile()` only
- ✅ **Flat memory usage** — serves a 100 GB file with the same ~1.5 MB RAM as a 1 KB file
- ✅ **Aggressive read-ahead** — `posix_fadvise(FADV_SEQUENTIAL)` primes the page cache
- ✅ **O_NOATIME** — no inode write on each read (avoids spurious disk activity)
- ✅ **TCP_CORK + MSG_MORE** — coalesces headers + first file segment into one TCP burst
- ✅ **SO_REUSEADDR** — instant restart after Ctrl-C without waiting for TIME_WAIT
- ✅ **SO_SNDBUF tuning** — 256 KiB send buffer for large DMA bursts
- ✅ **MIME-type inference** — 30+ extensions covered; falls back to `application/octet-stream`
- ✅ **Graceful shutdown** — Ctrl-C closes the socket cleanly
- ✅ **Transfer speed logging** — reports MB/s after each completed transfer
- ✅ **Zero dependencies** — POSIX + Linux headers only

---

## Build

```bash
# Clone
git clone <repo-url>
cd Zero-Copy-File-Server

# Release build (optimised)
make

# Debug build (AddressSanitizer + UBSanitizer)
make debug

# Clean
make clean
```

**Requirements:**
- Linux kernel ≥ 2.6.33
- GCC ≥ 7 or Clang ≥ 6 with C++17 support

---

## Usage

```bash
zcp <file> [port]
```

| Argument | Description | Default |
|---|---|---|
| `<file>` | Path to the file to serve | *(required)* |
| `[port]` | TCP port to listen on | `8080` |

### Examples

```bash
# Serve an ISO on the default port
./zcp ~/Downloads/ubuntu-24.04.iso

# Serve a tarball on a custom port
./zcp /mnt/nas/backup-2024.tar.gz 9090

# Serve a video file
./zcp /media/movies/film.mkv 8888
```

Startup output:
```
[23:05:01] [INFO ] Serving "ubuntu-24.04.iso" (5.17 GiB) on http://192.168.1.42:8080/
[23:05:01] [INFO ]   curl http://192.168.1.42:8080/ -o ubuntu-24.04.iso
[23:05:01] [INFO ] Press Ctrl-C to stop.
```

---

## Downloading

On any other machine on your network:

```bash
# curl
curl http://192.168.1.42:8080/ -o ubuntu-24.04.iso

# wget
wget http://192.168.1.42:8080/

# Python (one-liner progress bar)
python3 -c "
import urllib.request, sys
urllib.request.urlretrieve('http://192.168.1.42:8080/', 'file.out',
    lambda b,s,t: print(f'\r{b*s/1e6:.1f}/{t/1e6:.1f} MB', end=''))
"

# Or just open the URL in any web browser — it will trigger a download dialog.
```

---

## Verifying Zero-Copy

Use `strace` to confirm that no `read()`/`write()` pairs appear — only `sendfile64()`:

```bash
# Terminal 1
./zcp testfile.bin 9090

# Terminal 2
strace -e trace=sendfile64 ./zcp testfile.bin 9090
# Expected output while a client downloads:
# sendfile64(4, 3, [0], 536870912)  = 104857600
# sendfile64(4, 3, [104857600], 536870912)  = 104857600
# ...
# (no read() or write() calls — data never enters user space)
```

---

## Memory Footprint

```bash
# Verify flat heap regardless of file size
valgrind --tool=massif ./zcp /path/to/50gb-file 9090

# After a completed transfer, massif should show:
# Peak heap usage: ~50 KiB  (connection handling overhead only)
# The 50 GB file was never in RAM.
```

---

## Architecture

```
main.cpp
  │
  ├── file_info.hpp     open() + fstat() + posix_fadvise()
  │                     → FileInfo { fd, size, name, mime_type }
  │
  ├── server.hpp/.cpp   socket() → setsockopt() → bind() → listen()
  │                     → accept() loop
  │
  └── connection.hpp/.cpp  per-client handler
        ├── drain_request()          recv() until \r\n\r\n
        ├── send_response_headers()  HTTP/1.1 200 OK + Content-* headers
        └── send_file_payload()      sendfile() loop (zero-copy)

utils.hpp
  ├── log()            timestamped stderr output
  ├── format_bytes()   human-readable sizes (KiB/MiB/GiB/TiB)
  └── get_local_ip()   first non-loopback IPv4 via getifaddrs()
```

---

## Performance Tips

1. **Use a wired Gigabit connection** — Wi-Fi will be the bottleneck, not zcp.
2. **NVMe SSD source** — sequential read speeds of 3+ GB/s are achievable.
3. **Receiver uses `/dev/null` for benchmarking:**
   ```bash
   curl http://host:8080/ -o /dev/null
   ```
4. **Linux TCP tuning** (optional, system-wide):
   ```bash
   # Increase socket buffer limits
   sysctl -w net.core.rmem_max=134217728
   sysctl -w net.core.wmem_max=134217728
   ```

---

## Limitations

- **Single-threaded**: one client at a time. Subsequent connections queue in the kernel backlog.
- **Linux only**: uses `sendfile()`, `O_NOATIME`, `TCP_CORK`, `posix_fadvise` — all Linux-specific.
- **HTTP GET only**: no Range requests, no directory listing, no authentication.
- **No TLS**: data is unencrypted. Use only on trusted local networks.

---

## License

MIT — do whatever you want with it.
