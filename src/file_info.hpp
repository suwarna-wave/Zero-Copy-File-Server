/**
 * @file file_info.hpp
 * @brief FileInfo struct and open_file() — RAII-safe file descriptor + metadata.
 *
 * Responsibilities:
 *   - Open the target file with O_RDONLY | O_NOATIME (no inode write on access).
 *   - Extract exact byte size via fstat().
 *   - Apply posix_fadvise(FADV_SEQUENTIAL) to hint aggressive kernel read-ahead.
 *   - Derive a MIME type string from the file extension.
 *
 * The caller owns the returned file descriptor and MUST close it (the Server
 * destructor handles this in normal operation).
 */

#pragma once

#include <fcntl.h>      // open(), O_RDONLY, O_NOATIME
#include <sys/stat.h>   // fstat(), struct stat
#include <sys/types.h>
#include <fcntl.h>
#include <unistd.h>     // close()

#include <stdexcept>
#include <string>
#include <unordered_map>

#include "utils.hpp"

// posix_fadvise is declared in fcntl.h on Linux but guarded by _GNU_SOURCE.
#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

namespace zcp {

// ─────────────────────────────────────────────
//  FileInfo
// ─────────────────────────────────────────────

/**
 * @brief Aggregates all static metadata about the file being served.
 *
 * Members:
 *   fd        — Open read-only file descriptor.  Caller must close() it.
 *   size      — Exact byte count from fstat().   Used for Content-Length.
 *   name      — Base filename (no directory).    Used in startup log.
 *   path      — Original full path.              Stored for re-open if needed.
 *   mime_type — HTTP Content-Type value.         Derived from extension.
 */
struct FileInfo {
    int         fd        = -1;
    off_t       size      = 0;
    std::string name;           ///< Base name, e.g. "archive.tar.gz"
    std::string path;           ///< Full path as supplied by the user
    std::string mime_type;      ///< e.g. "video/mp4"
};

// ─────────────────────────────────────────────
//  MIME type map
// ─────────────────────────────────────────────

/**
 * @brief Return the HTTP Content-Type for a given file extension.
 *
 * Covers the most common binary/text/media types.  Falls back to
 * "application/octet-stream" for unknown extensions, which instructs browsers
 * to offer a download dialog rather than trying to render the content.
 *
 * @param extension Lower-cased file extension WITHOUT the leading dot (e.g. "mp4").
 * @return HTTP media-type string.
 */
inline std::string mime_for_extension(const std::string& extension) {
    // Static map initialised once per process.
    static const std::unordered_map<std::string, std::string> kMimeMap = {
        // Archives / binary blobs
        { "bin",  "application/octet-stream" },
        { "iso",  "application/octet-stream" },
        { "img",  "application/octet-stream" },
        { "gz",   "application/gzip"         },
        { "bz2",  "application/x-bzip2"      },
        { "xz",   "application/x-xz"         },
        { "zip",  "application/zip"           },
        { "tar",  "application/x-tar"         },
        { "7z",   "application/x-7z-compressed" },
        // Video
        { "mp4",  "video/mp4"                },
        { "mkv",  "video/x-matroska"         },
        { "avi",  "video/x-msvideo"          },
        { "mov",  "video/quicktime"           },
        { "webm", "video/webm"               },
        // Audio
        { "mp3",  "audio/mpeg"               },
        { "flac", "audio/flac"               },
        { "wav",  "audio/wav"                },
        { "ogg",  "audio/ogg"                },
        // Images
        { "jpg",  "image/jpeg"               },
        { "jpeg", "image/jpeg"               },
        { "png",  "image/png"                },
        { "gif",  "image/gif"                },
        { "webp", "image/webp"               },
        // Text / documents
        { "txt",  "text/plain"               },
        { "csv",  "text/csv"                 },
        { "json", "application/json"         },
        { "xml",  "application/xml"          },
        { "pdf",  "application/pdf"          },
    };

    const auto it = kMimeMap.find(extension);
    return (it != kMimeMap.end()) ? it->second : "application/octet-stream";
}

// ─────────────────────────────────────────────
//  open_file()
// ─────────────────────────────────────────────

/**
 * @brief Open a file and populate a FileInfo struct.
 *
 * Steps performed:
 *   1. Derive the base name and lowercase extension from the path.
 *   2. Open with O_RDONLY | O_NOATIME so the kernel does NOT update the
 *      file's atime inode field on each read — avoids a gratuitous disk
 *      write per transfer on rotating media.
 *      (Falls back to plain O_RDONLY if O_NOATIME is denied — e.g. non-owner.)
 *   3. Call fstat() to obtain the exact byte size for the Content-Length header.
 *   4. Call posix_fadvise(FADV_SEQUENTIAL) to tell the kernel to aggressively
 *      pre-load pages into the page cache ahead of our sendfile() calls.
 *   5. Reject zero-byte files (nothing useful to serve).
 *
 * @param path Absolute or relative path to the file to serve.
 * @return Populated FileInfo.  Caller must close(FileInfo::fd).
 * @throws std::runtime_error on any I/O failure.
 */
inline FileInfo open_file(const std::string& path) {
    FileInfo info;
    info.path = path;

    // ── 1. Derive base name ──────────────────────────────────────────────────
    const auto slash_pos = path.rfind('/');
    info.name = (slash_pos == std::string::npos) ? path : path.substr(slash_pos + 1);

    // ── 2. Derive MIME type from lower-cased extension ───────────────────────
    std::string ext;
    const auto dot_pos = info.name.rfind('.');
    if (dot_pos != std::string::npos) {
        ext = info.name.substr(dot_pos + 1);
        // Lower-case the extension so "MP4" and "mp4" both match.
        for (char& c : ext) { c = static_cast<char>(::tolower(static_cast<unsigned char>(c))); }
    }
    info.mime_type = mime_for_extension(ext);

    // ── 3. Open the file ─────────────────────────────────────────────────────
    // O_NOATIME: suppress atime updates to eliminate one disk write per transfer.
    // This flag may be denied if the caller doesn't own the file; fall back
    // gracefully so we can still serve files owned by other users (e.g. root).
    info.fd = ::open(path.c_str(), O_RDONLY | O_NOATIME);
    if (info.fd < 0) {
        // Retry without O_NOATIME (permission denied is EPERM on Linux).
        if (errno == EPERM) {
            info.fd = ::open(path.c_str(), O_RDONLY);
        }
        if (info.fd < 0) {
            throw std::runtime_error("open(\"" + path + "\"): " + ::strerror(errno));
        }
    }

    // ── 4. Stat the open fd ──────────────────────────────────────────────────
    // Using fstat() (not stat()) avoids a TOCTOU race: we operate on the
    // already-open descriptor rather than re-resolving the path.
    struct stat st{};
    if (::fstat(info.fd, &st) != 0) {
        const int err = errno;
        ::close(info.fd);
        throw std::runtime_error("fstat(\"" + path + "\"): " + ::strerror(err));
    }

    if (!S_ISREG(st.st_mode)) {
        ::close(info.fd);
        throw std::runtime_error("\"" + path + "\" is not a regular file");
    }

    info.size = st.st_size;

    if (info.size == 0) {
        ::close(info.fd);
        throw std::runtime_error("\"" + path + "\" is empty — nothing to serve");
    }

    // ── 5. Advise sequential read-ahead ─────────────────────────────────────
    // posix_fadvise tells the kernel's page-cache prefetcher that we will
    // read the file linearly from start to finish, so it should read ahead
    // aggressively.  sendfile() will benefit immediately.
    // Failure is non-fatal: the transfer still works, just without the hint.
    if (::posix_fadvise(info.fd, 0, 0, POSIX_FADV_SEQUENTIAL) != 0) {
        log(LogLevel::WARN, "posix_fadvise(FADV_SEQUENTIAL) failed (non-fatal): "
            + std::string(::strerror(errno)));
    }

    return info;
}

} // namespace zcp
