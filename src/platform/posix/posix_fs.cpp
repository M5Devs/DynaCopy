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

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__APPLE__)
#define DC_STAT_ATIM(st) ((st).st_atimespec)
#define DC_STAT_MTIM(st) ((st).st_mtimespec)
#else
#define DC_STAT_ATIM(st) ((st).st_atim)
#define DC_STAT_MTIM(st) ((st).st_mtim)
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
    out.atime_sec = static_cast<std::int64_t>(DC_STAT_ATIM(st).tv_sec);
    out.atime_nsec = static_cast<std::uint32_t>(DC_STAT_ATIM(st).tv_nsec);
    out.mtime_sec = static_cast<std::int64_t>(DC_STAT_MTIM(st).tv_sec);
    out.mtime_nsec = static_cast<std::uint32_t>(DC_STAT_MTIM(st).tv_nsec);
    out.read_only = (st.st_mode & S_IWUSR) == 0;
    out.hidden = !name.empty() && name[0] == '.';
}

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
    DIR* dir = ::opendir(path.c_str());
    if (dir == nullptr) {
        set_error_from_native(err, errno, "opendir(" + path + ")");
        return nullptr;
    }
    std::unique_ptr<DirReader> reader(new DirReader());
    reader->impl_.reset(new Impl());
    reader->impl_->dir = dir;
    reader->impl_->path = path;
    return reader;
}

void DirReader::close() {
    if (impl_ && impl_->dir != nullptr) {
        ::closedir(impl_->dir);
        impl_->dir = nullptr;
    }
}

bool DirReader::next(DirEntry& out, Error& err) {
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
