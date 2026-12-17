// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Common value types shared by the engine and the platform layer.

#ifndef DYNACOPY_TYPES_H
#define DYNACOPY_TYPES_H

#include <cstdint>
#include <string>

namespace dynacopy {

/// Kind of a filesystem entry as reported by the platform layer.
enum class FileType {
    Regular,
    Directory,
    Symlink,
    Other
};

/// Metadata for a single directory entry. Populated by pal::DirReader and
/// pal::get_file_info. Timestamps are split into seconds/nanoseconds so the
/// value round-trips through both POSIX and Win32 without loss of precision
/// where the underlying filesystem supports it.
struct DirEntry {
    std::string name;          ///< Entry name only (no directory component).
    FileType type = FileType::Other;
    std::uint64_t size = 0;    ///< Logical size in bytes (0 for non-regular files).
    std::int64_t atime_sec = 0;
    std::uint32_t atime_nsec = 0;
    std::int64_t mtime_sec = 0;
    std::uint32_t mtime_nsec = 0;
    bool read_only = false;
    bool hidden = false;
};

/// Portable, coarse-grained error classification. The original OS error code
/// is preserved separately in Error::native for diagnostics.
enum class ErrorCode {
    None = 0,
    NotFound,
    AccessDenied,
    AlreadyExists,
    NotADirectory,
    IsADirectory,
    InvalidArgument,
    TooManyOpenFiles,
    NoSpace,
    IoError,
    Unsupported,
    Busy,        ///< Transient: resource temporarily busy or locked.
    Cancelled,   ///< Operation cancelled by the caller.
    Unknown
};

inline const char* to_string(ErrorCode code) {
    switch (code) {
        case ErrorCode::None:            return "none";
        case ErrorCode::NotFound:        return "not-found";
        case ErrorCode::AccessDenied:    return "access-denied";
        case ErrorCode::AlreadyExists:   return "already-exists";
        case ErrorCode::NotADirectory:   return "not-a-directory";
        case ErrorCode::IsADirectory:    return "is-a-directory";
        case ErrorCode::InvalidArgument: return "invalid-argument";
        case ErrorCode::TooManyOpenFiles:return "too-many-open-files";
        case ErrorCode::NoSpace:         return "no-space";
        case ErrorCode::IoError:         return "io-error";
        case ErrorCode::Unsupported:     return "unsupported";
        case ErrorCode::Busy:            return "busy";
        case ErrorCode::Cancelled:       return "cancelled";
        case ErrorCode::Unknown:         return "unknown";
    }
    return "unknown";
}

/// True for errors that are worth retrying (sharing/lock violations, EBUSY).
inline bool is_transient_error(ErrorCode code) {
    return code == ErrorCode::Busy;
}

/// How symbolic links encountered in the source tree are handled.
enum class SymlinkPolicy {
    Skip,        ///< Leave links out of the destination.
    CopyLink,    ///< Recreate the link (preserve).
    Dereference  ///< Follow the link and copy the target's contents.
};

/// Safe platform default: preserve links on POSIX, skip on Windows (creating
/// links there may require elevated privileges or Developer Mode).
inline SymlinkPolicy default_symlink_policy() {
#if defined(_WIN32)
    return SymlinkPolicy::Skip;
#else
    return SymlinkPolicy::CopyLink;
#endif
}

/// Result of a platform operation. Default-constructed Error means success.
struct Error {
    ErrorCode code = ErrorCode::None;
    int native = 0;            ///< errno or GetLastError(), 0 when not applicable.
    std::string message;       ///< Human readable detail, may be empty.

    bool ok() const { return code == ErrorCode::None; }
    explicit operator bool() const { return code != ErrorCode::None; }
    void clear() {
        code = ErrorCode::None;
        native = 0;
        message.clear();
    }
};

/// Timestamps used when restoring metadata on a destination file/directory.
struct FileTimes {
    std::int64_t atime_sec = 0;
    std::uint32_t atime_nsec = 0;
    std::int64_t mtime_sec = 0;
    std::uint32_t mtime_nsec = 0;

    static FileTimes from_entry(const DirEntry& entry) {
        FileTimes t;
        t.atime_sec = entry.atime_sec;
        t.atime_nsec = entry.atime_nsec;
        t.mtime_sec = entry.mtime_sec;
        t.mtime_nsec = entry.mtime_nsec;
        return t;
    }
};

}  // namespace dynacopy

#endif  // DYNACOPY_TYPES_H
