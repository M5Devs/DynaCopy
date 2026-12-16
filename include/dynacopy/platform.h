// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Platform Abstraction Layer (PAL).
//
// Every function here is implemented directly against native OS primitives:
//   * Win32 : FindFirstFileExW / CreateFileW / ReadFile / WriteFile /
//             SetFileTime / CreateDirectoryW (with \\?\ long-path support).
//   * POSIX : opendir / readdir / lstat / open / read / write / utimensat /
//             mkdir / posix_fallocate.
// std::filesystem is deliberately not used anywhere in this layer.

#ifndef DYNACOPY_PLATFORM_H
#define DYNACOPY_PLATFORM_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "dynacopy/types.h"

namespace dynacopy {
namespace pal {

/// How a file is opened by open_file().
enum class OpenMode {
    Read,                 ///< Open existing file for reading.
    WriteCreateTruncate,  ///< Create or truncate, open for writing.
    WriteCreate           ///< Create if missing, keep existing contents.
};

/// Streaming directory reader. Entries are returned one at a time so very
/// large directories never need to be materialised in memory.
class DirReader {
public:
    /// Opens @p path for enumeration. Returns nullptr on failure and fills
    /// @p err. Only regular entries are returned; "." and ".." are filtered.
    static std::unique_ptr<DirReader> open(const std::string& path, Error& err);

    ~DirReader();
    DirReader(DirReader&& other) noexcept;
    DirReader& operator=(DirReader&& other) noexcept;
    DirReader(const DirReader&) = delete;
    DirReader& operator=(const DirReader&) = delete;

    /// Fetches the next entry. Returns false when the directory is exhausted
    /// (err stays clear) or on error (err is set).
    bool next(DirEntry& out, Error& err);

    /// Releases the native directory handle early.
    void close();

private:
    DirReader();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// RAII wrapper around a native file descriptor / HANDLE.
class FileHandle {
public:
    FileHandle() = default;
    ~FileHandle();

    FileHandle(FileHandle&& other) noexcept;
    FileHandle& operator=(FileHandle&& other) noexcept;
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;

    bool valid() const { return native_ != kInvalid; }

    /// Closes the handle if open. Safe to call repeatedly.
    void reset();

    /// Reads up to @p n bytes. Returns the number of bytes read (0 == EOF) or
    /// -1 on error.
    std::int64_t read(void* buffer, std::size_t n, Error& err);

    /// Writes up to @p n bytes. Returns the number of bytes written or -1.
    /// Callers must loop on short writes.
    std::int64_t write(const void* buffer, std::size_t n, Error& err);

    /// Hints the OS to allocate @p size bytes up front (posix_fallocate /
    /// SetEndOfFile, with graceful fallback). Best effort: returns false and
    /// fills @p err only on a hard failure.
    bool preallocate(std::uint64_t size, Error& err);

    /// Sets the logical file length.
    bool truncate(std::uint64_t size, Error& err);

    /// Flushes userspace/kernel buffers to the device.
    bool flush(Error& err);

    std::intptr_t native_handle() const { return native_; }

private:
    friend FileHandle open_file(const std::string& path, OpenMode mode, Error& err);

    static constexpr std::intptr_t kInvalid = -1;
    explicit FileHandle(std::intptr_t native) : native_(native) {}

    std::intptr_t native_ = kInvalid;
};

// --- File operations -------------------------------------------------------

FileHandle open_file(const std::string& path, OpenMode mode, Error& err);

// --- Directory & metadata operations --------------------------------------

/// Creates a single directory (parent must exist).
bool create_directory(const std::string& path, Error& err);

/// Creates a directory and every missing parent component.
bool create_directories(const std::string& path, Error& err);

bool remove_file(const std::string& path, Error& err);
bool remove_directory(const std::string& path, Error& err);

/// Applies access/modification times to @p path.
bool set_file_times(const std::string& path, const FileTimes& times, Error& err);

/// lstat-style metadata lookup (does not follow symlinks).
bool get_file_info(const std::string& path, DirEntry& out, Error& err);

bool path_exists(const std::string& path);
bool is_directory(const std::string& path);

// --- Diagnostics -----------------------------------------------------------

/// Maps a native error code (errno / GetLastError) to a portable ErrorCode.
ErrorCode classify_native_error(int native_code);

/// Returns a human-readable string for a native error code.
std::string native_error_message(int native_code);

/// Fills @p err from the last OS error, including a message.
void set_error_from_native(Error& err, int native_code, const std::string& context);

// --- Path helpers ----------------------------------------------------------

/// Lexically normalises a path: collapses duplicate separators, removes "."
/// components and resolves ".." where possible. Does not touch the filesystem.
std::string normalize_path(const std::string& path);

/// Converts a possibly relative path to an absolute one using the process
/// working directory. Does not require the path to exist.
std::string absolute_path(const std::string& path);

std::string path_join(const std::string& base, const std::string& child);
std::string path_parent(const std::string& path);
std::string path_filename(const std::string& path);
bool path_is_absolute(const std::string& path);

}  // namespace pal
}  // namespace dynacopy

#endif  // DYNACOPY_PLATFORM_H
