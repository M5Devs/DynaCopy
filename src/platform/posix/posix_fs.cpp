// DynaCopy - ultra-fast cross-platform file copy engine
// SPDX-License-Identifier: GPL-3.0-or-later
//
// POSIX implementation of the platform abstraction layer.
//
// Uses only native primitives: opendir/readdir/lstat for enumeration,
// open/read/write for data movement, utimensat for metadata, mkdir/rmdir and
// posix_fallocate (with ftruncate fallback) for allocation. No std::filesystem.

#if !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "dynacopy/platform.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#if defined(SYS_copy_file_range)
#define DYNACOPY_HAVE_COPY_FILE_RANGE 1
#endif
#endif

#if defined(__APPLE__)
#include <copyfile.h>
#if defined(__has_include)
#if __has_include(<sys/clonefile.h>)
#include <sys/clonefile.h>
#define DYNACOPY_HAVE_CLONEFILE 1
#endif
#endif
#endif

#if defined(__APPLE__)
#if defined(_POSIX_C_SOURCE) && !defined(_DARWIN_C_SOURCE)
#define DC_STAT_ATIME_SEC(st) ((st).st_atime)
#define DC_STAT_ATIME_NSEC(st) ((st).st_atimensec)
#define DC_STAT_MTIME_SEC(st) ((st).st_mtime)
#define DC_STAT_MTIME_NSEC(st) ((st).st_mtimensec)
#else
#define DC_STAT_ATIME_SEC(st) ((st).st_atimespec.tv_sec)
#define DC_STAT_ATIME_NSEC(st) ((st).st_atimespec.tv_nsec)
#define DC_STAT_MTIME_SEC(st) ((st).st_mtimespec.tv_sec)
#define DC_STAT_MTIME_NSEC(st) ((st).st_mtimespec.tv_nsec)
#endif
#else
#define DC_STAT_ATIME_SEC(st) ((st).st_atim.tv_sec)
#define DC_STAT_ATIME_NSEC(st) ((st).st_atim.tv_nsec)
#define DC_STAT_MTIME_SEC(st) ((st).st_mtim.tv_sec)
#define DC_STAT_MTIME_NSEC(st) ((st).st_mtim.tv_nsec)
#endif

namespace dynacopy {
namespace pal {
namespace {

std::string errno_message(int code) {
    char buffer[256] = {0};
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
    const char* message = ::strerror_r(code, buffer, sizeof(buffer));
    return message != nullptr ? std::string(message) : std::string();
#else
    if (::strerror_r(code, buffer, sizeof(buffer)) == 0) {
        return std::string(buffer);
    }
    return std::string();
#endif
}

FileType file_type_from_mode(mode_t mode) {
    if (S_ISREG(mode)) return FileType::Regular;
    if (S_ISDIR(mode)) return FileType::Directory;
    if (S_ISLNK(mode)) return FileType::Symlink;
    return FileType::Other;
}

void fill_entry(const std::string& name, const struct stat& st, DirEntry& out) {
    out.name = name;
    out.type = file_type_from_mode(st.st_mode);
    out.size = st.st_size < 0 ? 0 : static_cast<std::uint64_t>(st.st_size);
    out.atime_sec = static_cast<std::int64_t>(DC_STAT_ATIME_SEC(st));
    out.atime_nsec = static_cast<std::uint32_t>(DC_STAT_ATIME_NSEC(st));
    out.mtime_sec = static_cast<std::int64_t>(DC_STAT_MTIME_SEC(st));
    out.mtime_nsec = static_cast<std::uint32_t>(DC_STAT_MTIME_NSEC(st));
    out.read_only = (st.st_mode & S_IWUSR) == 0;
    out.hidden = !name.empty() && name[0] == '.';
}

bool control_proceed(const CopyControl* control, Error& err) {
    if (control == nullptr) {
        return true;
    }
    if (control->should_cancel && control->should_cancel()) {
        err.code = ErrorCode::Cancelled;
        err.message = "cancelled";
        return false;
    }
    if (control->pause_gate && !control->pause_gate()) {
        err.code = ErrorCode::Cancelled;
        err.message = "cancelled";
        return false;
    }
    return true;
}

void report_bytes(const CopyControl* control, std::uint64_t bytes) {
    if (control != nullptr && control->on_bytes && bytes > 0) {
        control->on_bytes(bytes);
    }
}

/// Buffered pread/pwrite loop starting at @p start. Updates @p total.
bool copy_buffered_fds(int in_fd, int out_fd, char* buffer, std::size_t buffer_size,
                       std::uint64_t start, const CopyControl* control,
                       std::uint64_t& total, Error& err) {
    std::uint64_t offset = start;
    total = start;
    for (;;) {
        if (!control_proceed(control, err)) {
            return false;
        }
        ssize_t got;
        do {
            got = ::pread(in_fd, buffer, buffer_size, static_cast<off_t>(offset));
        } while (got < 0 && errno == EINTR);
        if (got < 0) {
            set_error_from_native(err, errno, "pread");
            return false;
        }
        if (got == 0) {
            break;
        }
        ssize_t written = 0;
        while (written < got) {
            ssize_t put;
            do {
                put = ::pwrite(out_fd, buffer + written,
                               static_cast<std::size_t>(got - written),
                               static_cast<off_t>(offset + static_cast<std::uint64_t>(written)));
            } while (put < 0 && errno == EINTR);
            if (put < 0) {
                set_error_from_native(err, errno, "pwrite");
                return false;
            }
            if (put == 0) {
                err.code = ErrorCode::IoError;
                err.message = "short write";
                return false;
            }
            written += put;
        }
        offset += static_cast<std::uint64_t>(got);
        total = offset;
        report_bytes(control, static_cast<std::uint64_t>(got));
    }
    return true;
}

#if defined(DYNACOPY_HAVE_COPY_FILE_RANGE)
/// Returns 1 on success, 0 on hard error/cancel (err set), -1 if the kernel or
/// filesystem does not support copy_file_range (caller should fall back).
int copy_range_fds(int in_fd, int out_fd, std::uint64_t limit,
                   const CopyControl* control, std::uint64_t& total, Error& err) {
    std::uint64_t in_offset = total;
    std::uint64_t out_offset = total;
    while (total < limit) {
        if (!control_proceed(control, err)) {
            return 0;
        }
        const std::uint64_t remaining = limit - total;
        const std::uint64_t chunk = std::min<std::uint64_t>(4u << 20, remaining);
        loff_t source_off = static_cast<loff_t>(in_offset);
        loff_t dest_off = static_cast<loff_t>(out_offset);
        const long copied = static_cast<long>(::syscall(
            SYS_copy_file_range, in_fd, &source_off, out_fd, &dest_off,
            static_cast<std::size_t>(chunk), 0u));
        if (copied < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int saved = errno;
            if (saved == ENOSYS || saved == EXDEV || saved == EINVAL ||
                saved == EOPNOTSUPP || saved == EPERM || saved == EBADF) {
                return -1;
            }
            set_error_from_native(err, saved, "copy_file_range");
            return 0;
        }
        if (copied == 0) {
            break;
        }
        in_offset += static_cast<std::uint64_t>(copied);
        out_offset += static_cast<std::uint64_t>(copied);
        total += static_cast<std::uint64_t>(copied);
        report_bytes(control, static_cast<std::uint64_t>(copied));
    }
    return 1;
}
#endif

}  // namespace

// --- DirReader -------------------------------------------------------------

struct DirReader::Impl {
    DIR* dir = nullptr;
    std::string path;

    ~Impl() {
        if (dir != nullptr) {
            ::closedir(dir);
        }
    }
};

DirReader::DirReader() = default;
DirReader::~DirReader() = default;
DirReader::DirReader(DirReader&& other) noexcept = default;
DirReader& DirReader::operator=(DirReader&& other) noexcept = default;

std::unique_ptr<DirReader> DirReader::open(const std::string& path, Error& err) {
    std::unique_ptr<Impl> impl(new Impl());
    DIR* dir = ::opendir(path.c_str());
    if (dir == nullptr) {
        set_error_from_native(err, errno, "opendir(" + path + ")");
        return nullptr;
    }
    impl->dir = dir;
    impl->path = path;
    std::unique_ptr<DirReader> reader(new DirReader());
    reader->impl_ = std::move(impl);
    return reader;
}

void DirReader::close() {
    if (impl_ && impl_->dir != nullptr) {
        ::closedir(impl_->dir);
        impl_->dir = nullptr;
    }
}

bool DirReader::next(DirEntry& out, Error& err) {
    err.clear();
    if (!impl_ || impl_->dir == nullptr) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "directory reader is not open";
        return false;
    }
    for (;;) {
        errno = 0;
        struct dirent* entry = ::readdir(impl_->dir);
        if (entry == nullptr) {
            if (errno != 0) {
                set_error_from_native(err, errno, "readdir(" + impl_->path + ")");
            }
            return false;
        }
        const char* name = entry->d_name;
        if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) {
            continue;
        }
        const std::string full = path_join(impl_->path, std::string(name));
        struct stat st;
        if (::lstat(full.c_str(), &st) != 0) {
            if (errno == ENOENT) {
                // The entry vanished between readdir and lstat; skip it.
                continue;
            }
            set_error_from_native(err, errno, "lstat(" + full + ")");
            return false;
        }
        fill_entry(std::string(name), st, out);
        return true;
    }
}

// --- FileHandle ------------------------------------------------------------

FileHandle::~FileHandle() { reset(); }

FileHandle::FileHandle(FileHandle&& other) noexcept : native_(other.native_) {
    other.native_ = kInvalid;
}

FileHandle& FileHandle::operator=(FileHandle&& other) noexcept {
    if (this != &other) {
        reset();
        native_ = other.native_;
        other.native_ = kInvalid;
    }
    return *this;
}

void FileHandle::reset() {
    if (native_ != kInvalid) {
        const int fd = static_cast<int>(native_);
        // Retrying close() on EINTR is deliberately avoided: on Linux the
        // descriptor is already released even when close() reports EINTR.
        ::close(fd);
        native_ = kInvalid;
    }
}

std::int64_t FileHandle::read(void* buffer, std::size_t n, Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "read on closed handle";
        return -1;
    }
    for (;;) {
        const ssize_t got = ::read(static_cast<int>(native_), buffer, n);
        if (got >= 0) {
            return static_cast<std::int64_t>(got);
        }
        if (errno == EINTR) {
            continue;
        }
        set_error_from_native(err, errno, "read");
        return -1;
    }
}

std::int64_t FileHandle::write(const void* buffer, std::size_t n, Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "write on closed handle";
        return -1;
    }
    for (;;) {
        const ssize_t put = ::write(static_cast<int>(native_), buffer, n);
        if (put >= 0) {
            return static_cast<std::int64_t>(put);
        }
        if (errno == EINTR) {
            continue;
        }
        set_error_from_native(err, errno, "write");
        return -1;
    }
}

bool FileHandle::preallocate(std::uint64_t size, Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "preallocate on closed handle";
        return false;
    }
    if (size == 0) {
        return true;
    }
    const int fd = static_cast<int>(native_);
#if defined(__APPLE__)
    // macOS has no posix_fallocate(); ftruncate is the portable fallback.
    if (::ftruncate(fd, static_cast<off_t>(size)) == 0) {
        return true;
    }
    set_error_from_native(err, errno, "ftruncate (preallocate)");
    return false;
#else
    int rc;
    do {
        rc = ::posix_fallocate(fd, 0, static_cast<off_t>(size));
    } while (rc == EINTR);
    if (rc == 0) {
        return true;
    }
    if (rc == EOPNOTSUPP || rc == ENOSYS || rc == EINVAL || rc == ENODEV) {
        // Filesystem does not support real allocation; fall back to setting
        // the logical length so writes still land at the right offsets.
        if (::ftruncate(fd, static_cast<off_t>(size)) == 0) {
            err.clear();
            return true;
        }
        set_error_from_native(err, errno, "ftruncate (fallback preallocate)");
        return false;
    }
    set_error_from_native(err, rc, "posix_fallocate");
    return false;
#endif
}

bool FileHandle::truncate(std::uint64_t size, Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "truncate on closed handle";
        return false;
    }
    if (::ftruncate(static_cast<int>(native_), static_cast<off_t>(size)) != 0) {
        set_error_from_native(err, errno, "ftruncate");
        return false;
    }
    return true;
}

bool FileHandle::flush(Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "flush on closed handle";
        return false;
    }
    if (::fsync(static_cast<int>(native_)) != 0) {
        set_error_from_native(err, errno, "fsync");
        return false;
    }
    return true;
}

// --- File operations -------------------------------------------------------

FileHandle open_file(const std::string& path, OpenMode mode, Error& err) {
    int flags = 0;
    switch (mode) {
        case OpenMode::Read:
            flags = O_RDONLY;
            break;
        case OpenMode::WriteCreateTruncate:
            flags = O_WRONLY | O_CREAT | O_TRUNC;
            break;
        case OpenMode::WriteCreate:
            flags = O_WRONLY | O_CREAT;
            break;
    }
#if defined(O_CLOEXEC)
    flags |= O_CLOEXEC;
#endif
    int fd = -1;
    for (;;) {
        fd = ::open(path.c_str(), flags, static_cast<mode_t>(0666));
        if (fd >= 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        set_error_from_native(err, errno, "open(" + path + ")");
        return FileHandle();
    }
    return FileHandle(static_cast<std::intptr_t>(fd));
}

// --- Whole-file copy -------------------------------------------------------

bool copy_file(const FileCopyRequest& request, FileCopyOutcome& outcome, Error& err) {
    outcome = FileCopyOutcome{};
    err.clear();
    if (!control_proceed(request.control, err)) {
        return false;
    }

#if defined(DYNACOPY_HAVE_CLONEFILE)
    // APFS copy-on-write clone: fastest possible, but only when the
    // destination does not already exist.
    if (request.allow_fast_path && request.expected_size >= request.fast_path_threshold &&
        !path_exists(request.destination)) {
        struct stat src_stat;
        if (::stat(request.source.c_str(), &src_stat) == 0 &&
            ::clonefile(request.source.c_str(), request.destination.c_str(), 0) == 0) {
            outcome.bytes_copied = static_cast<std::uint64_t>(src_stat.st_size);
            outcome.used_fast_path = true;
            report_bytes(request.control, outcome.bytes_copied);
            if (request.preserve_timestamps) {
                Error time_err;
                set_file_times(request.destination, request.times, time_err);
            }
            return true;
        }
    }
#endif

    FileHandle input = open_file(request.source, OpenMode::Read, err);
    if (!input.valid()) {
        return false;
    }
    FileHandle output = open_file(request.destination, OpenMode::WriteCreateTruncate, err);
    if (!output.valid()) {
        return false;
    }
    if (request.expected_size > 0) {
        Error alloc_err;
        output.preallocate(request.expected_size, alloc_err);
    }

    const int in_fd = static_cast<int>(input.native_handle());
    const int out_fd = static_cast<int>(output.native_handle());

    std::uint64_t actual_size = request.expected_size;
    struct stat src_stat;
    if (::fstat(in_fd, &src_stat) == 0 && src_stat.st_size >= 0) {
        actual_size = static_cast<std::uint64_t>(src_stat.st_size);
    }

    std::vector<char> fallback_buffer;
    char* buffer = static_cast<char*>(request.buffer);
    std::size_t buffer_size = request.buffer_size;
    if (buffer == nullptr || buffer_size == 0) {
        buffer_size = 64 * 1024;
        fallback_buffer.resize(buffer_size);
        buffer = fallback_buffer.data();
    }

    std::uint64_t total = 0;
    bool used_fast = false;
    bool ok = true;

#if defined(__APPLE__)
    // fcopyfile cannot be interrupted mid-file, so only use it when no control
    // hooks are installed; otherwise the chunked loop keeps pause/cancel snappy.
    if (request.allow_fast_path && request.control == nullptr &&
        actual_size >= request.fast_path_threshold && actual_size > 0) {
        if (::fcopyfile(in_fd, out_fd, nullptr, COPYFILE_DATA) == 0) {
            total = actual_size;
            used_fast = true;
        } else if (::ftruncate(out_fd, 0) != 0) {
            set_error_from_native(err, errno, "ftruncate (fcopyfile fallback)");
            ok = false;
        }
    }
#endif

#if defined(DYNACOPY_HAVE_COPY_FILE_RANGE)
    if (ok && !used_fast && request.allow_fast_path &&
        actual_size >= request.fast_path_threshold && actual_size > 0) {
        const int range_result =
            copy_range_fds(in_fd, out_fd, actual_size, request.control, total, err);
        if (range_result == 1) {
            used_fast = true;
        } else if (range_result == 0) {
            ok = false;
        }
        // range_result == -1: unsupported here, fall through to buffered copy.
    }
#endif

    if (ok && !used_fast) {
        ok = copy_buffered_fds(in_fd, out_fd, buffer, buffer_size, total, request.control,
                               total, err);
    }

    if (ok && ::ftruncate(out_fd, static_cast<off_t>(total)) != 0) {
        set_error_from_native(err, errno, "ftruncate (final size)");
        ok = false;
    }

    output.reset();
    input.reset();

    if (!ok) {
        Error cleanup_err;
        remove_file(request.destination, cleanup_err);
        return false;
    }

    if (request.preserve_timestamps) {
        Error time_err;
        set_file_times(request.destination, request.times, time_err);
    }

    outcome.bytes_copied = total;
    outcome.used_fast_path = used_fast;
    return true;
}

// --- Directory & metadata operations --------------------------------------

bool create_directory(const std::string& path, Error& err) {
    if (::mkdir(path.c_str(), static_cast<mode_t>(0777)) == 0) {
        return true;
    }
    const int saved = errno;
    if (saved == EEXIST && is_directory(path)) {
        return true;
    }
    set_error_from_native(err, saved, "mkdir(" + path + ")");
    return false;
}

bool create_directories(const std::string& path, Error& err) {
    const std::string normalized = normalize_path(path);
    if (normalized.empty() || normalized == "." || normalized == "/") {
        return true;
    }

    std::string current;
    std::size_t start = 0;
    if (normalized[0] == '/') {
        current = "/";
        start = 1;
    }
    while (start <= normalized.size()) {
        const std::size_t slash = normalized.find('/', start);
        const std::size_t end = (slash == std::string::npos) ? normalized.size() : slash;
        const std::string component = normalized.substr(start, end - start);
        if (!component.empty()) {
            if (current.empty()) {
                current = component;
            } else if (current == "/") {
                current += component;
            } else {
                current += "/";
                current += component;
            }
            if (!create_directory(current, err)) {
                return false;
            }
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

bool remove_file(const std::string& path, Error& err) {
    if (::unlink(path.c_str()) != 0) {
        set_error_from_native(err, errno, "unlink(" + path + ")");
        return false;
    }
    return true;
}

bool remove_directory(const std::string& path, Error& err) {
    if (::rmdir(path.c_str()) != 0) {
        set_error_from_native(err, errno, "rmdir(" + path + ")");
        return false;
    }
    return true;
}

bool set_file_times(const std::string& path, const FileTimes& times, Error& err) {
    struct timespec ts[2];
    ts[0].tv_sec = static_cast<time_t>(times.atime_sec);
    ts[0].tv_nsec = static_cast<long>(times.atime_nsec);
    ts[1].tv_sec = static_cast<time_t>(times.mtime_sec);
    ts[1].tv_nsec = static_cast<long>(times.mtime_nsec);

    if (::utimensat(AT_FDCWD, path.c_str(), ts, 0) == 0) {
        return true;
    }
    const int saved = errno;
#if defined(ENOSYS)
    if (saved == ENOSYS) {
        // Very old kernels: degrade to microsecond-precision utimes().
        struct timeval tv[2];
        tv[0].tv_sec = ts[0].tv_sec;
        tv[0].tv_usec = ts[0].tv_nsec / 1000;
        tv[1].tv_sec = ts[1].tv_sec;
        tv[1].tv_usec = ts[1].tv_nsec / 1000;
        if (::utimes(path.c_str(), tv) == 0) {
            return true;
        }
        set_error_from_native(err, errno, "utimes(" + path + ")");
        return false;
    }
#endif
    set_error_from_native(err, saved, "utimensat(" + path + ")");
    return false;
}

bool get_file_info(const std::string& path, DirEntry& out, Error& err) {
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0) {
        set_error_from_native(err, errno, "lstat(" + path + ")");
        return false;
    }
    fill_entry(path_filename(path), st, out);
    return true;
}

bool get_file_info_follow(const std::string& path, DirEntry& out, Error& err) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) {
        set_error_from_native(err, errno, "stat(" + path + ")");
        return false;
    }
    fill_entry(path_filename(path), st, out);
    return true;
}

bool path_exists(const std::string& path) {
    struct stat st;
    return ::lstat(path.c_str(), &st) == 0;
}

bool is_directory(const std::string& path) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) {
        return false;
    }
    return S_ISDIR(st.st_mode);
}

// --- Volume space ----------------------------------------------------------

bool get_disk_space(const std::string& path, DiskSpaceInfo& out, Error& err) {
    if (path.empty()) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "empty path for disk space query";
        return false;
    }
    // statvfs needs an existing path; walk up to the nearest ancestor.
    std::string probe = path;
    while (!probe.empty() && !path_exists(probe)) {
        const std::string parent = path_parent(probe);
        if (parent.empty() || parent == probe) {
            break;
        }
        probe = parent;
    }
    if (probe.empty()) {
        probe = "/";
    }

    struct statvfs stats;
    std::memset(&stats, 0, sizeof(stats));
    if (::statvfs(probe.c_str(), &stats) != 0) {
        set_error_from_native(err, errno, "statvfs(" + probe + ")");
        return false;
    }
    const std::uint64_t fragment = stats.f_frsize != 0 ? stats.f_frsize
                                                       : stats.f_bsize;
    out.total_bytes = static_cast<std::uint64_t>(stats.f_blocks) * fragment;
    out.free_bytes = static_cast<std::uint64_t>(stats.f_bfree) * fragment;
    out.available_bytes =
        static_cast<std::uint64_t>(stats.f_bavail) * fragment;
    err.clear();
    return true;
}

std::uint64_t get_available_disk_space(const std::string& path) {
    DiskSpaceInfo info;
    Error err;
    return get_disk_space(path, info, err) ? info.available_bytes : 0;
}

// --- Symbolic links --------------------------------------------------------

bool read_symlink(const std::string& path, std::string& target, Error& err) {
    std::vector<char> buffer(256);
    for (;;) {
        const ssize_t length = ::readlink(path.c_str(), buffer.data(), buffer.size());
        if (length < 0) {
            set_error_from_native(err, errno, "readlink(" + path + ")");
            return false;
        }
        if (static_cast<std::size_t>(length) < buffer.size()) {
            target.assign(buffer.data(), static_cast<std::size_t>(length));
            return true;
        }
        buffer.resize(buffer.size() * 2);
    }
}

bool create_symlink(const std::string& target, const std::string& link_path,
                    bool target_is_directory, Error& err) {
    (void)target_is_directory;  // POSIX infers the type from the target.
    if (::symlink(target.c_str(), link_path.c_str()) != 0) {
        set_error_from_native(err, errno, "symlink(" + link_path + ")");
        return false;
    }
    return true;
}

bool canonical_path(const std::string& path, std::string& out, Error& err) {
    char* resolved = ::realpath(path.c_str(), nullptr);
    if (resolved == nullptr) {
        set_error_from_native(err, errno, "realpath(" + path + ")");
        return false;
    }
    out.assign(resolved);
    std::free(resolved);
    return true;
}

// --- Diagnostics -----------------------------------------------------------

ErrorCode classify_native_error(int native_code) {
    switch (native_code) {
        case 0:
            return ErrorCode::None;
        case ENOENT:
            return ErrorCode::NotFound;
        case EACCES:
        case EPERM:
            return ErrorCode::AccessDenied;
        case EEXIST:
            return ErrorCode::AlreadyExists;
        case ENOTDIR:
            return ErrorCode::NotADirectory;
        case EISDIR:
            return ErrorCode::IsADirectory;
        case EINVAL:
            return ErrorCode::InvalidArgument;
        case EMFILE:
        case ENFILE:
            return ErrorCode::TooManyOpenFiles;
        case EBUSY:
#ifdef ETXTBSY
        case ETXTBSY:
#endif
        case EAGAIN:  // EWOULDBLOCK is the same value on Linux/macOS.
            return ErrorCode::Busy;
#ifdef ECANCELED
        case ECANCELED:
            return ErrorCode::Cancelled;
#endif
        case ENOSPC:
#ifdef EDQUOT
        case EDQUOT:
#endif
            return ErrorCode::NoSpace;
        case EIO:
            return ErrorCode::IoError;
#if defined(ENOSYS) && defined(EOPNOTSUPP)
        case ENOSYS:
        case EOPNOTSUPP:
            return ErrorCode::Unsupported;
#endif
        default:
            return ErrorCode::Unknown;
    }
}

std::string native_error_message(int native_code) { return errno_message(native_code); }

void set_error_from_native(Error& err, int native_code, const std::string& context) {
    err.code = classify_native_error(native_code);
    err.native = native_code;
    const std::string detail = native_error_message(native_code);
    if (context.empty()) {
        err.message = detail;
    } else if (detail.empty()) {
        err.message = context;
    } else {
        err.message = context + ": " + detail;
    }
}

// --- Path helpers ----------------------------------------------------------

bool path_is_absolute(const std::string& path) {
    return !path.empty() && path[0] == '/';
}

std::string normalize_path(const std::string& path) {
    if (path.empty()) {
        return std::string(".");
    }
    const bool absolute = path[0] == '/';
    std::vector<std::string> parts;
    std::size_t i = 0;
    while (i <= path.size()) {
        std::size_t slash = path.find('/', i);
        if (slash == std::string::npos) {
            slash = path.size();
        }
        const std::string part = path.substr(i, slash - i);
        if (!part.empty() && part != ".") {
            if (part == "..") {
                if (!parts.empty() && parts.back() != "..") {
                    parts.pop_back();
                } else if (!absolute) {
                    parts.push_back(part);
                }
            } else {
                parts.push_back(part);
            }
        }
        if (slash == path.size()) {
            break;
        }
        i = slash + 1;
    }

    std::string result;
    if (absolute) {
        result = "/";
    }
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k > 0) {
            result += "/";
        }
        result += parts[k];
    }
    if (result.empty()) {
        result = ".";
    }
    return result;
}

std::string absolute_path(const std::string& path) {
    if (path.empty()) {
        return std::string();
    }
    if (path_is_absolute(path)) {
        return normalize_path(path);
    }
    std::vector<char> buffer(512);
    for (;;) {
        if (::getcwd(buffer.data(), buffer.size()) != nullptr) {
            break;
        }
        if (errno != ERANGE) {
            return normalize_path(path);
        }
        buffer.resize(buffer.size() * 2);
    }
    return normalize_path(std::string(buffer.data()) + "/" + path);
}

std::string path_join(const std::string& base, const std::string& child) {
    if (base.empty()) {
        return child;
    }
    if (child.empty()) {
        return base;
    }
    if (path_is_absolute(child)) {
        return child;
    }
    if (base.back() == '/') {
        return base + child;
    }
    return base + "/" + child;
}

std::string path_parent(const std::string& path) {
    const std::string normalized = normalize_path(path);
    if (normalized == "/" || normalized == "." || normalized == "..") {
        return normalized;
    }
    const std::size_t slash = normalized.find_last_of('/');
    if (slash == std::string::npos) {
        return std::string(".");
    }
    if (slash == 0) {
        return std::string("/");
    }
    return normalized.substr(0, slash);
}

std::string path_filename(const std::string& path) {
    const std::string normalized = normalize_path(path);
    if (normalized == "/" || normalized == "." || normalized == "..") {
        return normalized;
    }
    const std::size_t slash = normalized.find_last_of('/');
    if (slash == std::string::npos) {
        return normalized;
    }
    return normalized.substr(slash + 1);
}

}  // namespace pal
}  // namespace dynacopy
