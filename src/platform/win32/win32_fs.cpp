// DynaCopy - ultra-fast cross-platform file copy engine
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Win32 implementation of the platform abstraction layer.
//
// Uses FindFirstFileExW / CreateFileW / ReadFile / WriteFile / SetFileTime /
// CreateDirectoryW directly. Paths are stored internally as UTF-8 and widened
// on the way to the OS; absolute paths are prefixed with \\?\ (or \\?\UNC\)
// so paths beyond MAX_PATH work without per-API opt-in.

#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0601  // Windows 7
#endif

#include "dynacopy/platform.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>
#include <winioctl.h>

#if !defined(FIND_FIRST_EX_LARGE_FETCH)
#define FIND_FIRST_EX_LARGE_FETCH 0x2
#endif

namespace dynacopy {
namespace pal {
namespace {

constexpr std::uint64_t kFiletimeUnixEpoch = 116444736000000000ULL;  // 100ns units

std::wstring utf8_to_wide(const std::string& text) {
    if (text.empty()) {
        return std::wstring();
    }
    const int needed = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                             static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        return std::wstring();
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                          static_cast<int>(text.size()), &wide[0], needed);
    return wide;
}

std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) {
        return std::string();
    }
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                             static_cast<int>(wide.size()), nullptr, 0,
                                             nullptr, nullptr);
    if (needed <= 0) {
        return std::string();
    }
    std::string text(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                          &text[0], needed, nullptr, nullptr);
    return text;
}

bool is_fully_qualified_wide(const std::wstring& wide) {
    if (wide.size() >= 3 && wide[1] == L':' && (wide[2] == L'\\' || wide[2] == L'/') &&
        std::iswalpha(static_cast<wint_t>(wide[0])) != 0) {
        return true;
    }
    return wide.size() >= 2 && wide[0] == L'\\' && wide[1] == L'\\';
}

/// Converts an internal UTF-8 path into a long-path-safe wide path.
std::wstring to_native_path(const std::string& path) {
    if (path.empty()) {
        return std::wstring();
    }
    std::wstring wide = utf8_to_wide(path);
    if (wide.empty()) {
        return std::wstring();
    }
    for (wchar_t& ch : wide) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    if (wide.rfind(L"\\\\?\\", 0) == 0) {
        return wide;
    }

    if (!is_fully_qualified_wide(wide)) {
        const DWORD needed = ::GetFullPathNameW(wide.c_str(), 0, nullptr, nullptr);
        if (needed != 0) {
            std::wstring full(static_cast<std::size_t>(needed), L'\0');
            const DWORD written =
                ::GetFullPathNameW(wide.c_str(), needed, &full[0], nullptr);
            if (written != 0 && written < needed) {
                full.resize(written);
                wide.swap(full);
            }
        }
    }

    if (wide.size() >= 2 && wide[0] == L'\\' && wide[1] == L'\\') {
        return std::wstring(L"\\\\?\\UNC\\") + wide.substr(2);
    }
    return std::wstring(L"\\\\?\\") + wide;
}

void filetime_to_unix(const FILETIME& ft, std::int64_t& seconds, std::uint32_t& nanos) {
    const std::uint64_t ticks =
        (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    const std::int64_t since =
        static_cast<std::int64_t>(ticks) - static_cast<std::int64_t>(kFiletimeUnixEpoch);
    std::int64_t whole = since / 10000000LL;
    std::int64_t remainder = since % 10000000LL;
    if (remainder < 0) {
        remainder += 10000000LL;
        --whole;
    }
    seconds = whole;
    nanos = static_cast<std::uint32_t>(remainder * 100LL);
}

FILETIME unix_to_filetime(std::int64_t seconds, std::uint32_t nanos) {
    const std::int64_t ticks = static_cast<std::int64_t>(kFiletimeUnixEpoch) +
                               seconds * 10000000LL +
                               static_cast<std::int64_t>(nanos / 100);
    const std::uint64_t unsigned_ticks = static_cast<std::uint64_t>(ticks);
    FILETIME ft;
    ft.dwLowDateTime = static_cast<DWORD>(unsigned_ticks & 0xFFFFFFFFULL);
    ft.dwHighDateTime = static_cast<DWORD>(unsigned_ticks >> 32);
    return ft;
}

FileType file_type_from_attributes(DWORD attributes) {
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return FileType::Symlink;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return FileType::Directory;
    }
    if ((attributes & FILE_ATTRIBUTE_DEVICE) != 0) {
        return FileType::Other;
    }
    return FileType::Regular;
}

void fill_entry(const std::string& name, DWORD attributes,
                const std::uint64_t size, const FILETIME& atime,
                const FILETIME& mtime, DirEntry& out) {
    out.name = name;
    out.type = file_type_from_attributes(attributes);
    out.size = size;
    filetime_to_unix(atime, out.atime_sec, out.atime_nsec);
    filetime_to_unix(mtime, out.mtime_sec, out.mtime_nsec);
    out.read_only = (attributes & FILE_ATTRIBUTE_READONLY) != 0;
    out.hidden = (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
}

std::string win32_message(DWORD code) {
    LPSTR buffer = nullptr;
    const DWORD length = ::FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buffer), 0, nullptr);
    std::string message;
    if (length != 0 && buffer != nullptr) {
        message.assign(buffer, length);
        ::LocalFree(buffer);
        while (!message.empty()) {
            const char last = message.back();
            if (last == '\r' || last == '\n' || last == ' ') {
                message.pop_back();
            } else {
                break;
            }
        }
    }
    return message;
}

constexpr std::uint64_t kUnbufferedSector = 4096;
constexpr std::size_t kMaxUnbufferedChunk = 4u << 20;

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

bool is_unsupported_io(DWORD code) {
    return code == ERROR_INVALID_PARAMETER || code == ERROR_NOT_SUPPORTED ||
           code == ERROR_INVALID_FUNCTION;
}

/// Performs one overlapped read or write at an explicit offset, waiting for
/// completion. Used only on handles opened with FILE_FLAG_OVERLAPPED.
bool overlapped_transfer(HANDLE handle, bool is_read, void* buffer, DWORD length,
                         std::uint64_t offset, DWORD& transferred, Error& err) {
    OVERLAPPED overlapped{};
    overlapped.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFu);
    overlapped.OffsetHigh = static_cast<DWORD>((offset >> 32) & 0xFFFFFFFFu);
    HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (event == nullptr) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "CreateEventW");
        return false;
    }
    overlapped.hEvent = event;

    const BOOL started = is_read ? ::ReadFile(handle, buffer, length, nullptr, &overlapped)
                                 : ::WriteFile(handle, buffer, length, nullptr, &overlapped);
    if (started == 0) {
        const DWORD code = ::GetLastError();
        if (code != ERROR_IO_PENDING) {
            ::CloseHandle(event);
            set_error_from_native(err, static_cast<int>(code),
                                  is_read ? "ReadFile" : "WriteFile");
            return false;
        }
        if (::WaitForSingleObject(event, INFINITE) != WAIT_OBJECT_0) {
            ::CloseHandle(event);
            err.code = ErrorCode::IoError;
            err.message = "overlapped wait failed";
            return false;
        }
    }

    DWORD bytes = 0;
    if (::GetOverlappedResult(handle, &overlapped, &bytes, FALSE) == 0) {
        const DWORD code = ::GetLastError();
        ::CloseHandle(event);
        set_error_from_native(err, static_cast<int>(code), "GetOverlappedResult");
        return false;
    }
    ::CloseHandle(event);
    transferred = bytes;
    return true;
}

struct SymlinkReparseData {
    USHORT SubstituteNameOffset;
    USHORT SubstituteNameLength;
    USHORT PrintNameOffset;
    USHORT PrintNameLength;
    ULONG Flags;
    WCHAR PathBuffer[1];
};

struct MountPointReparseData {
    USHORT SubstituteNameOffset;
    USHORT SubstituteNameLength;
    USHORT PrintNameOffset;
    USHORT PrintNameLength;
    WCHAR PathBuffer[1];
};

struct ReparseData {
    ULONG ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    union {
        SymlinkReparseData Symlink;
        MountPointReparseData MountPoint;
    } u;
};

}  // namespace

// --- DirReader -------------------------------------------------------------

struct DirReader::Impl {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::wstring search_path;
    WIN32_FIND_DATAW data{};
    bool first = true;
    bool exhausted = false;

    ~Impl() {
        if (handle != INVALID_HANDLE_VALUE) {
            ::FindClose(handle);
        }
    }
};

DirReader::DirReader() = default;
DirReader::~DirReader() = default;
DirReader::DirReader(DirReader&& other) noexcept = default;
DirReader& DirReader::operator=(DirReader&& other) noexcept = default;

std::unique_ptr<DirReader> DirReader::open(const std::string& path, Error& err) {
    const std::wstring native = to_native_path(path);
    if (native.empty()) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "empty or invalid directory path";
        return nullptr;
    }
    std::wstring search = native;
    if (search.empty() || search.back() != L'\\') {
        search += L'\\';
    }
    search += L'*';

    std::unique_ptr<DirReader> reader(new DirReader());
    reader->impl_.reset(new Impl());
    reader->impl_->search_path = search;
    FINDEX_INFO_LEVELS level = FindExInfoBasic;
    DWORD find_flags = FIND_FIRST_EX_LARGE_FETCH;
    for (int attempt = 0; attempt < 2; ++attempt) {
        reader->impl_->handle = ::FindFirstFileExW(
            search.c_str(), level, &reader->impl_->data, FindExSearchNameMatch,
            nullptr, find_flags);
        if (reader->impl_->handle != INVALID_HANDLE_VALUE) {
            break;
        }
        const DWORD code = ::GetLastError();
        if (code != ERROR_INVALID_PARAMETER && code != ERROR_NOT_SUPPORTED &&
            code != ERROR_INVALID_FUNCTION) {
            break;
        }
        // Some filesystems/redirectors reject the basic info level or the
        // large-fetch flag; retry with the most conservative request.
        level = FindExInfoStandard;
        find_flags = 0;
    }

    if (reader->impl_->handle == INVALID_HANDLE_VALUE) {
        const DWORD code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND && is_directory(path)) {
            // The directory exists but contains no entries.
            reader->impl_->exhausted = true;
            return reader;
        }
        set_error_from_native(err, static_cast<int>(code), "FindFirstFileExW(" + path + ")");
        return nullptr;
    }
    return reader;
}

void DirReader::close() {
    if (impl_ && impl_->handle != INVALID_HANDLE_VALUE) {
        ::FindClose(impl_->handle);
        impl_->handle = INVALID_HANDLE_VALUE;
    }
}

bool DirReader::next(DirEntry& out, Error& err) {
    err.clear();
    if (!impl_ || impl_->exhausted) {
        return false;
    }
    for (;;) {
        if (!impl_->first) {
            if (::FindNextFileW(impl_->handle, &impl_->data) == 0) {
                const DWORD code = ::GetLastError();
                if (code != ERROR_NO_MORE_FILES) {
                    set_error_from_native(err, static_cast<int>(code),
                                          "FindNextFileW(" + wide_to_utf8(impl_->search_path) + ")");
                }
                return false;
            }
        }
        impl_->first = false;

        const std::wstring name_wide = impl_->data.cFileName;
        if (name_wide == L"." || name_wide == L"..") {
            continue;
        }
        const std::uint64_t size =
            (static_cast<std::uint64_t>(impl_->data.nFileSizeHigh) << 32) |
            impl_->data.nFileSizeLow;
        fill_entry(wide_to_utf8(name_wide), impl_->data.dwFileAttributes, size,
                   impl_->data.ftLastAccessTime, impl_->data.ftLastWriteTime, out);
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
        ::CloseHandle(reinterpret_cast<HANDLE>(native_));
        native_ = kInvalid;
    }
}

std::int64_t FileHandle::read(void* buffer, std::size_t n, Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "read on closed handle";
        return -1;
    }
    DWORD got = 0;
    const DWORD request = static_cast<DWORD>(n > 0xFFFFFFFFu ? 0xFFFFFFFFu : n);
    if (::ReadFile(reinterpret_cast<HANDLE>(native_), buffer, request, &got, nullptr) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "ReadFile");
        return -1;
    }
    return static_cast<std::int64_t>(got);
}

std::int64_t FileHandle::write(const void* buffer, std::size_t n, Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "write on closed handle";
        return -1;
    }
    DWORD put = 0;
    const DWORD request = static_cast<DWORD>(n > 0xFFFFFFFFu ? 0xFFFFFFFFu : n);
    if (::WriteFile(reinterpret_cast<HANDLE>(native_), buffer, request, &put, nullptr) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "WriteFile");
        return -1;
    }
    return static_cast<std::int64_t>(put);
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
    HANDLE handle = reinterpret_cast<HANDLE>(native_);
    LARGE_INTEGER distance;
    distance.QuadPart = static_cast<LONGLONG>(size);
    if (::SetFilePointerEx(handle, distance, nullptr, FILE_BEGIN) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "SetFilePointerEx");
        return false;
    }
    if (::SetEndOfFile(handle) == 0) {
        const DWORD code = ::GetLastError();
        LARGE_INTEGER zero;
        zero.QuadPart = 0;
        ::SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN);
        set_error_from_native(err, static_cast<int>(code), "SetEndOfFile");
        return false;
    }
    // SetFileValidData avoids zero-filling on NTFS but needs SeManageVolume;
    // ignore failure, it is only a speed hint.
    ::SetFileValidData(handle, static_cast<LONGLONG>(size));

    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    if (::SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "SetFilePointerEx");
        return false;
    }
    return true;
}

bool FileHandle::truncate(std::uint64_t size, Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "truncate on closed handle";
        return false;
    }
    HANDLE handle = reinterpret_cast<HANDLE>(native_);
    LARGE_INTEGER distance;
    distance.QuadPart = static_cast<LONGLONG>(size);
    if (::SetFilePointerEx(handle, distance, nullptr, FILE_BEGIN) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "SetFilePointerEx");
        return false;
    }
    if (::SetEndOfFile(handle) == 0) {
        const DWORD code = ::GetLastError();
        LARGE_INTEGER zero;
        zero.QuadPart = 0;
        ::SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN);
        set_error_from_native(err, static_cast<int>(code), "SetEndOfFile");
        return false;
    }
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    ::SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN);
    return true;
}

bool FileHandle::flush(Error& err) {
    if (native_ == kInvalid) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "flush on closed handle";
        return false;
    }
    if (::FlushFileBuffers(reinterpret_cast<HANDLE>(native_)) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "FlushFileBuffers");
        return false;
    }
    return true;
}

// --- File operations -------------------------------------------------------

FileHandle open_file(const std::string& path, OpenMode mode, Error& err) {
    DWORD access = 0;
    DWORD creation = 0;
    switch (mode) {
        case OpenMode::Read:
            access = GENERIC_READ;
            creation = OPEN_EXISTING;
            break;
        case OpenMode::WriteCreateTruncate:
            access = GENERIC_WRITE;
            creation = CREATE_ALWAYS;
            break;
        case OpenMode::WriteCreate:
            access = GENERIC_WRITE;
            creation = OPEN_ALWAYS;
            break;
    }
    const std::wstring native = to_native_path(path);
    HANDLE handle = ::CreateFileW(
        native.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, creation, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "CreateFileW(" + path + ")");
        return FileHandle();
    }
    return FileHandle(reinterpret_cast<std::intptr_t>(handle));
}

// --- Whole-file copy -------------------------------------------------------

namespace {

bool copy_buffered_windows(HANDLE input, HANDLE output, char* buffer,
                           std::size_t buffer_size, const CopyControl* control,
                           std::uint64_t& total, Error& err) {
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    if (::SetFilePointerEx(input, zero, nullptr, FILE_BEGIN) == 0 ||
        ::SetFilePointerEx(output, zero, nullptr, FILE_BEGIN) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "SetFilePointerEx (copy start)");
        return false;
    }
    std::uint64_t offset = 0;
    total = 0;
    for (;;) {
        if (!control_proceed(control, err)) {
            return false;
        }
        const DWORD request =
            static_cast<DWORD>(std::min<std::size_t>(buffer_size, 0xFFFFFFFFu));
        if (request == 0) {
            err.code = ErrorCode::InvalidArgument;
            err.message = "zero-sized copy buffer";
            return false;
        }
        DWORD got = 0;
        if (::ReadFile(input, buffer, request, &got, nullptr) == 0) {
            const DWORD read_error = ::GetLastError();
            if (read_error == ERROR_HANDLE_EOF) {
                break;
            }
            set_error_from_native(err, static_cast<int>(read_error), "ReadFile");
            return false;
        }
        if (got == 0) {
            break;
        }
        DWORD written = 0;
        while (written < got) {
            DWORD put = 0;
            if (::WriteFile(output, buffer + static_cast<std::size_t>(written), got - written, &put, nullptr) == 0) {
                set_error_from_native(err, static_cast<int>(::GetLastError()), "WriteFile");
                return false;
            }
            if (put == 0) {
                err.code = ErrorCode::IoError;
                err.message = "short write";
                return false;
            }
            written += put;
        }
        offset += got;
        total = offset;
        report_bytes(control, got);
    }

    LARGE_INTEGER position;
    position.QuadPart = static_cast<LONGLONG>(offset);
    if (::SetFilePointerEx(output, position, nullptr, FILE_BEGIN) == 0 ||
        ::SetEndOfFile(output) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "SetEndOfFile");
        return false;
    }
    return true;
}

/// Unbuffered + overlapped path for large files. Handles a tail that is not a
/// multiple of the sector size by finishing it with a buffered handle.
/// Returns false with @p err cleared when the platform/filesystem does not
/// support the fast path, so the caller can fall back to buffered I/O.
bool copy_unbuffered_windows(const FileCopyRequest& request, std::uint64_t actual_size,
                             FileCopyOutcome& outcome, Error& err) {
    const std::uint64_t sector = kUnbufferedSector;
    const std::uint64_t aligned_size = actual_size - (actual_size % sector);
    if (aligned_size == 0 || request.buffer == nullptr ||
        request.buffer_size < static_cast<std::size_t>(sector)) {
        return false;
    }
    std::size_t chunk =
        request.buffer_size - (request.buffer_size % static_cast<std::size_t>(sector));
    if (chunk == 0) {
        return false;
    }
    if (chunk > kMaxUnbufferedChunk) {
        chunk = kMaxUnbufferedChunk;
    }

    const std::wstring source = to_native_path(request.source);
    const std::wstring destination = to_native_path(request.destination);
    HANDLE input = ::CreateFileW(
        source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED |
            FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (input == INVALID_HANDLE_VALUE) {
        return false;
    }
    HANDLE output = ::CreateFileW(
        destination.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        ::CloseHandle(input);
        return false;
    }

    // Best-effort preallocation. SetFileValidData needs SeManageVolumePrivilege;
    // if it is unavailable the file simply stays zero-initialised and writes
    // still land correctly, so its failure is ignored.
    LARGE_INTEGER size_value;
    size_value.QuadPart = static_cast<LONGLONG>(actual_size);
    if (::SetFilePointerEx(output, size_value, nullptr, FILE_BEGIN) != 0 &&
        ::SetEndOfFile(output) != 0) {
        (void)::SetFileValidData(output, size_value.QuadPart);
    }
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    ::SetFilePointerEx(output, zero, nullptr, FILE_BEGIN);

    bool ok = true;
    std::uint64_t offset = 0;
    while (ok && offset < aligned_size) {
        if (!control_proceed(request.control, err)) {
            ok = false;
            break;
        }
        const std::uint64_t remaining = aligned_size - offset;
        const DWORD length = static_cast<DWORD>(
            std::min<std::uint64_t>(static_cast<std::uint64_t>(chunk), remaining));
        DWORD got = 0;
        Error io_err;
        if (!overlapped_transfer(input, true, request.buffer, length, offset, got, io_err)) {
            if (io_err.native == ERROR_HANDLE_EOF) {
                // The source shrank after it was scanned; treat it as EOF.
                err.clear();
                break;
            }
            if (io_err.code == ErrorCode::Cancelled ||
                !is_unsupported_io(static_cast<DWORD>(io_err.native))) {
                err = io_err;
            }
            ok = false;
            break;
        }
        if (got == 0) {
            break;
        }
        DWORD written = 0;
        Error write_err;
        if (!overlapped_transfer(output, false, request.buffer, got, offset, written,
                                 write_err)) {
            if (write_err.code == ErrorCode::Cancelled ||
                !is_unsupported_io(static_cast<DWORD>(write_err.native))) {
                err = write_err;
            }
            ok = false;
            break;
        }
        if (written != got) {
            err.code = ErrorCode::IoError;
            err.message = "short unbuffered write";
            ok = false;
            break;
        }
        offset += got;
        outcome.bytes_copied = offset;
        report_bytes(request.control, got);
    }

    if (ok && offset < actual_size) {
        // Finish the sub-sector tail with ordinary buffered I/O.
        ::CloseHandle(input);
        ::CloseHandle(output);
        input = INVALID_HANDLE_VALUE;
        output = INVALID_HANDLE_VALUE;

        HANDLE tail_in = ::CreateFileW(
            source.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        HANDLE tail_out = ::CreateFileW(
            destination.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (tail_in == INVALID_HANDLE_VALUE || tail_out == INVALID_HANDLE_VALUE) {
            const DWORD code = ::GetLastError();
            if (tail_in != INVALID_HANDLE_VALUE) {
                ::CloseHandle(tail_in);
            }
            if (tail_out != INVALID_HANDLE_VALUE) {
                ::CloseHandle(tail_out);
            }
            set_error_from_native(err, static_cast<int>(code), "CreateFileW (tail)");
            ok = false;
        } else {
            LARGE_INTEGER position;
            position.QuadPart = static_cast<LONGLONG>(offset);
            if (::SetFilePointerEx(tail_in, position, nullptr, FILE_BEGIN) == 0 ||
                ::SetFilePointerEx(tail_out, position, nullptr, FILE_BEGIN) == 0) {
                set_error_from_native(err, static_cast<int>(::GetLastError()),
                                      "SetFilePointerEx (tail start)");
                ok = false;
            }

            std::uint64_t remaining = actual_size - offset;
            while (ok && remaining > 0) {
                if (!control_proceed(request.control, err)) {
                    ok = false;
                    break;
                }
                const DWORD length = static_cast<DWORD>(
                    std::min<std::uint64_t>(static_cast<std::uint64_t>(chunk), remaining));
                DWORD got = 0;
                if (::ReadFile(tail_in, request.buffer, length, &got, nullptr) == 0) {
                    const DWORD read_error = ::GetLastError();
                    if (read_error == ERROR_HANDLE_EOF) {
                        break;
                    }
                    set_error_from_native(err, static_cast<int>(read_error),
                                          "ReadFile (tail)");
                    ok = false;
                    break;
                }
                if (got == 0) {
                    break;
                }
                DWORD written = 0;
                while (written < got) {
                    DWORD put = 0;
                    if (::WriteFile(tail_out, static_cast<char*>(request.buffer) + static_cast<std::size_t>(written),
                                    got - written, &put, nullptr) == 0) {
                        set_error_from_native(err, static_cast<int>(::GetLastError()),
                                              "WriteFile (tail)");
                        ok = false;
                        break;
                    }
                    if (put == 0) {
                        err.code = ErrorCode::IoError;
                        err.message = "short tail write";
                        ok = false;
                        break;
                    }
                    written += put;
                }
                if (!ok) {
                    break;
                }
                offset += got;
                remaining -= got;
                outcome.bytes_copied = offset;
                report_bytes(request.control, got);
            }

            LARGE_INTEGER final_position;
            final_position.QuadPart = static_cast<LONGLONG>(offset);
            if (ok && ::SetFilePointerEx(tail_out, final_position, nullptr, FILE_BEGIN) == 0) {
                set_error_from_native(err, static_cast<int>(::GetLastError()),
                                      "SetFilePointerEx (tail end)");
                ok = false;
            }
            if (ok && ::SetEndOfFile(tail_out) == 0) {
                set_error_from_native(err, static_cast<int>(::GetLastError()),
                                      "SetEndOfFile (tail)");
                ok = false;
            }
            if (ok) {
                ::FlushFileBuffers(tail_out);
            }
            ::CloseHandle(tail_in);
            ::CloseHandle(tail_out);
        }
    } else if (ok) {
        LARGE_INTEGER final_position;
        final_position.QuadPart = static_cast<LONGLONG>(offset);
        if (::SetFilePointerEx(output, final_position, nullptr, FILE_BEGIN) == 0) {
            set_error_from_native(err, static_cast<int>(::GetLastError()),
                                  "SetFilePointerEx (unbuffered end)");
            ok = false;
        }
        if (ok && ::SetEndOfFile(output) == 0) {
            set_error_from_native(err, static_cast<int>(::GetLastError()), "SetEndOfFile");
            ok = false;
        }
        if (ok) {
            ::FlushFileBuffers(output);
        }
        ::CloseHandle(input);
        ::CloseHandle(output);
        input = INVALID_HANDLE_VALUE;
        output = INVALID_HANDLE_VALUE;
    }

    if (input != INVALID_HANDLE_VALUE) {
        ::CloseHandle(input);
    }
    if (output != INVALID_HANDLE_VALUE) {
        ::CloseHandle(output);
    }

    if (!ok) {
        Error cleanup_err;
        remove_file(request.destination, cleanup_err);
        return false;
    }
    outcome.used_fast_path = true;
    return true;
}

}  // namespace

bool copy_file(const FileCopyRequest& request, FileCopyOutcome& outcome, Error& err) {
    outcome = FileCopyOutcome{};
    err.clear();
    if (!control_proceed(request.control, err)) {
        return false;
    }

    std::uint64_t actual_size = request.expected_size;
    if (request.allow_fast_path && actual_size >= request.fast_path_threshold &&
        actual_size >= kUnbufferedSector) {
        const std::wstring probe_path = to_native_path(request.source);
        HANDLE probe = ::CreateFileW(
            probe_path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (probe == INVALID_HANDLE_VALUE) {
            set_error_from_native(err, static_cast<int>(::GetLastError()),
                                  "CreateFileW(" + request.source + ")");
            return false;
        }
        LARGE_INTEGER size_value;
        if (::GetFileSizeEx(probe, &size_value) != 0) {
            actual_size = static_cast<std::uint64_t>(size_value.QuadPart);
        }
        ::CloseHandle(probe);
    }

    if (request.allow_fast_path && actual_size >= request.fast_path_threshold &&
        actual_size >= kUnbufferedSector) {
        Error fast_err;
        FileCopyOutcome fast_outcome;
        if (copy_unbuffered_windows(request, actual_size, fast_outcome, fast_err)) {
            if (request.preserve_timestamps) {
                Error time_err;
                set_file_times(request.destination, request.times, time_err);
            }
            outcome = fast_outcome;
            return true;
        }
        if (fast_err.code == ErrorCode::Cancelled) {
            err = fast_err;
            return false;
        }
        if (fast_err.code != ErrorCode::None) {
            err = fast_err;
            return false;
        }
        // Unsupported fast path: fall through to buffered I/O.
    }

    const std::wstring source = to_native_path(request.source);
    const std::wstring destination = to_native_path(request.destination);
    HANDLE input = ::CreateFileW(
        source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (input == INVALID_HANDLE_VALUE) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "CreateFileW(" + request.source + ")");
        return false;
    }
    HANDLE output = ::CreateFileW(
        destination.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "CreateFileW(" + request.destination + ")");
        ::CloseHandle(input);
        return false;
    }

    if (request.expected_size > 0) {
        LARGE_INTEGER size_value;
        size_value.QuadPart = static_cast<LONGLONG>(request.expected_size);
        if (::SetFilePointerEx(output, size_value, nullptr, FILE_BEGIN) != 0 &&
            ::SetEndOfFile(output) != 0) {
            (void)::SetFileValidData(output, size_value.QuadPart);
        }
        LARGE_INTEGER zero;
        zero.QuadPart = 0;
        ::SetFilePointerEx(output, zero, nullptr, FILE_BEGIN);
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
    bool ok =
        copy_buffered_windows(input, output, buffer, buffer_size, request.control, total, err);
    if (ok) {
        LARGE_INTEGER end_position;
        end_position.QuadPart = static_cast<LONGLONG>(total);
        if (::SetFilePointerEx(output, end_position, nullptr, FILE_BEGIN) == 0 ||
            ::SetEndOfFile(output) == 0) {
            set_error_from_native(err, static_cast<int>(::GetLastError()),
                                  "SetEndOfFile (buffered end)");
            ok = false;
        }
    }
    ::CloseHandle(input);
    ::CloseHandle(output);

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
    outcome.used_fast_path = false;
    return true;
}

// --- Directory & metadata operations --------------------------------------

bool create_directory(const std::string& path, Error& err) {
    const std::wstring native = to_native_path(path);
    if (::CreateDirectoryW(native.c_str(), nullptr) != 0) {
        return true;
    }
    const DWORD code = ::GetLastError();
    if (code == ERROR_ALREADY_EXISTS && is_directory(path)) {
        return true;
    }
    set_error_from_native(err, static_cast<int>(code), "CreateDirectoryW(" + path + ")");
    return false;
}

bool create_directories(const std::string& path, Error& err) {
    const std::string normalized = normalize_path(path);
    if (normalized.empty() || normalized == "." || normalized == "\\") {
        return true;
    }

    std::string current;
    std::size_t pos = 0;
    const std::string long_unc_prefix = "\\\\?\\UNC\\";
    const std::string long_prefix = "\\\\?\\";
    if (normalized.rfind(long_unc_prefix, 0) == 0) {
        const std::size_t server_start = long_unc_prefix.size();
        const std::size_t server_end = normalized.find('\\', server_start);
        if (server_end == std::string::npos) {
            return true;
        }
        const std::size_t share_end = normalized.find('\\', server_end + 1);
        if (share_end == std::string::npos) {
            return true;
        }
        current = normalized.substr(0, share_end);
        pos = share_end + 1;
    } else if (normalized.rfind(long_prefix, 0) == 0 &&
               normalized.size() >= long_prefix.size() + 2 &&
               normalized[long_prefix.size() + 1] == ':') {
        current = normalized.substr(0, long_prefix.size() + 2);
        pos = long_prefix.size() + 2;
        if (pos < normalized.size() && normalized[pos] == '\\') {
            current += '\\';
            ++pos;
        }
    } else if (normalized.size() >= 2 && normalized[1] == ':' &&
               std::isalpha(static_cast<unsigned char>(normalized[0])) != 0) {
        current = normalized.substr(0, 2);
        pos = 2;
        if (pos < normalized.size() && normalized[pos] == '\\') {
            current += '\\';
            ++pos;
        }
    } else if (normalized.size() >= 2 && normalized[0] == '\\' && normalized[1] == '\\') {
        const std::size_t server_end = normalized.find('\\', 2);
        if (server_end == std::string::npos) {
            return true;
        }
        const std::size_t share_end = normalized.find('\\', server_end + 1);
        if (share_end == std::string::npos) {
            return true;
        }
        current = normalized.substr(0, share_end);
        pos = share_end + 1;
    } else if (!normalized.empty() && normalized[0] == '\\') {
        current = "\\";
        pos = 1;
    }

    while (pos <= normalized.size()) {
        std::size_t sep = normalized.find('\\', pos);
        if (sep == std::string::npos) {
            sep = normalized.size();
        }
        const std::string component = normalized.substr(pos, sep - pos);
        if (!component.empty()) {
            if (!current.empty() && current.back() != '\\') {
                current += '\\';
            }
            current += component;
            if (!create_directory(current, err)) {
                return false;
            }
        }
        if (sep == normalized.size()) {
            break;
        }
        pos = sep + 1;
    }
    return true;
}

bool remove_file(const std::string& path, Error& err) {
    const std::wstring native = to_native_path(path);
    if (::DeleteFileW(native.c_str()) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()), "DeleteFileW(" + path + ")");
        return false;
    }
    return true;
}

bool remove_directory(const std::string& path, Error& err) {
    const std::wstring native = to_native_path(path);
    if (::RemoveDirectoryW(native.c_str()) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "RemoveDirectoryW(" + path + ")");
        return false;
    }
    return true;
}

bool set_file_times(const std::string& path, const FileTimes& times, Error& err) {
    const std::wstring native = to_native_path(path);
    HANDLE handle = ::CreateFileW(native.c_str(), FILE_WRITE_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "CreateFileW(FILE_WRITE_ATTRIBUTES)(" + path + ")");
        return false;
    }
    const FILETIME atime = unix_to_filetime(times.atime_sec, times.atime_nsec);
    const FILETIME mtime = unix_to_filetime(times.mtime_sec, times.mtime_nsec);
    const BOOL ok = ::SetFileTime(handle, nullptr, &atime, &mtime);
    const DWORD code = ok == 0 ? ::GetLastError() : 0;
    ::CloseHandle(handle);
    if (ok == 0) {
        set_error_from_native(err, static_cast<int>(code), "SetFileTime(" + path + ")");
        return false;
    }
    return true;
}

bool get_file_info(const std::string& path, DirEntry& out, Error& err) {
    const std::wstring native = to_native_path(path);
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (::GetFileAttributesExW(native.c_str(), GetFileExInfoStandard, &data) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "GetFileAttributesExW(" + path + ")");
        return false;
    }
    const std::uint64_t size =
        (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    fill_entry(path_filename(path), data.dwFileAttributes, size, data.ftLastAccessTime,
               data.ftLastWriteTime, out);
    return true;
}

bool get_file_info_follow(const std::string& path, DirEntry& out, Error& err) {
    const std::wstring native = to_native_path(path);
    HANDLE handle = ::CreateFileW(
        native.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "CreateFileW(" + path + ")");
        return false;
    }
    BY_HANDLE_FILE_INFORMATION data;
    const BOOL ok = ::GetFileInformationByHandle(handle, &data);
    const DWORD code = ok == 0 ? ::GetLastError() : 0;
    ::CloseHandle(handle);
    if (ok == 0) {
        set_error_from_native(err, static_cast<int>(code), "GetFileInformationByHandle(" + path + ")");
        return false;
    }
    const std::uint64_t size =
        (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    fill_entry(path_filename(path), data.dwFileAttributes, size, data.ftLastAccessTime,
               data.ftLastWriteTime, out);
    return true;
}

bool path_exists(const std::string& path) {
    const std::wstring native = to_native_path(path);
    return ::GetFileAttributesW(native.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool is_directory(const std::string& path) {
    const std::wstring native = to_native_path(path);
    const DWORD attributes = ::GetFileAttributesW(native.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return true;
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        DirEntry followed;
        Error err;
        return get_file_info_follow(path, followed, err) &&
               followed.type == FileType::Directory;
    }
    return false;
}

// --- Volume space ----------------------------------------------------------

bool get_disk_space(const std::string& path, DiskSpaceInfo& out, Error& err) {
    if (path.empty()) {
        err.code = ErrorCode::InvalidArgument;
        err.message = "empty path for disk space query";
        return false;
    }
    // GetDiskFreeSpaceExW needs an existing path; walk up to the nearest
    // ancestor so a not-yet-created destination still resolves its volume.
    std::string probe = path;
    while (!probe.empty() && ::GetFileAttributesW(to_native_path(probe).c_str()) ==
                                 INVALID_FILE_ATTRIBUTES) {
        const std::string parent = path_parent(probe);
        if (parent.empty() || parent == probe) {
            break;
        }
        probe = parent;
    }
    if (probe.empty()) {
        return false;
    }

    ULARGE_INTEGER available;
    ULARGE_INTEGER total;
    ULARGE_INTEGER free_bytes;
    available.QuadPart = 0;
    total.QuadPart = 0;
    free_bytes.QuadPart = 0;
    if (::GetDiskFreeSpaceExW(to_native_path(probe).c_str(), &available, &total,
                             &free_bytes) == 0) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "GetDiskFreeSpaceExW(" + probe + ")");
        return false;
    }
    out.total_bytes = total.QuadPart;
    out.free_bytes = free_bytes.QuadPart;
    out.available_bytes = available.QuadPart;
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
    const std::wstring native = to_native_path(path);
    HANDLE handle = ::CreateFileW(
        native.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "CreateFileW(" + path + ")");
        return false;
    }

    std::vector<BYTE> raw(16 * 1024);
    DWORD returned = 0;
    const BOOL ok = ::DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, nullptr, 0,
                                      raw.data(), static_cast<DWORD>(raw.size()),
                                      &returned, nullptr);
    const DWORD code = ok == 0 ? ::GetLastError() : 0;
    ::CloseHandle(handle);
    if (ok == 0) {
        set_error_from_native(err, static_cast<int>(code), "DeviceIoControl(" + path + ")");
        return false;
    }
    if (static_cast<std::size_t>(returned) < sizeof(ReparseData)) {
        err.code = ErrorCode::Unsupported;
        err.message = "short reparse data for " + path;
        return false;
    }

    ReparseData header;
    std::memcpy(&header, raw.data(), sizeof(header));
    const std::size_t union_offset = offsetof(ReparseData, u);
    const BYTE* name_base = raw.data() + union_offset;
    const std::size_t available = static_cast<std::size_t>(returned) - union_offset;

    USHORT offset = 0;
    USHORT length = 0;
    if (header.ReparseTag == IO_REPARSE_TAG_SYMLINK) {
        if (header.u.Symlink.PrintNameLength > 0) {
            offset = header.u.Symlink.PrintNameOffset;
            length = header.u.Symlink.PrintNameLength;
        } else {
            offset = header.u.Symlink.SubstituteNameOffset;
            length = header.u.Symlink.SubstituteNameLength;
        }
    } else if (header.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT) {
        if (header.u.MountPoint.PrintNameLength > 0) {
            offset = header.u.MountPoint.PrintNameOffset;
            length = header.u.MountPoint.PrintNameLength;
        } else {
            offset = header.u.MountPoint.SubstituteNameOffset;
            length = header.u.MountPoint.SubstituteNameLength;
        }
    } else {
        err.code = ErrorCode::Unsupported;
        err.message = "unsupported reparse point type for " + path;
        return false;
    }

    if (length == 0 || (length % sizeof(WCHAR)) != 0 ||
        static_cast<std::size_t>(offset) + length > available) {
        err.code = ErrorCode::Unsupported;
        err.message = "invalid symlink target for " + path;
        return false;
    }
    std::wstring wide(static_cast<std::size_t>(length / sizeof(WCHAR)), L'\0');
    std::memcpy(&wide[0], name_base + static_cast<std::size_t>(offset), length);
    // NT names are stored with an \??\ prefix; strip it for a portable target.
    if (wide.rfind(L"\\??\\UNC\\", 0) == 0) {
        wide = L"\\\\" + wide.substr(8);
    } else if (wide.rfind(L"\\??\\", 0) == 0) {
        wide = wide.substr(4);
    }
    target = wide_to_utf8(wide);
    return true;
}

bool create_symlink(const std::string& target, const std::string& link_path,
                    bool target_is_directory, Error& err) {
    std::wstring wide_target = utf8_to_wide(target);
    for (wchar_t& ch : wide_target) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    const std::wstring native_link = to_native_path(link_path);

    constexpr DWORD kSymlinkFlagDirectory = 0x1;
    constexpr DWORD kSymlinkFlagAllowUnprivileged = 0x2;

    DWORD flags = kSymlinkFlagAllowUnprivileged;
    if (target_is_directory) {
        flags |= kSymlinkFlagDirectory;
    }
    if (::CreateSymbolicLinkW(native_link.c_str(), wide_target.c_str(), flags) != 0) {
        return true;
    }
    DWORD code = ::GetLastError();
    if (code == ERROR_INVALID_PARAMETER) {
        // Pre-Windows 10 1703 does not understand the unprivileged flag.
        const DWORD fallback = target_is_directory ? kSymlinkFlagDirectory : 0;
        if (::CreateSymbolicLinkW(native_link.c_str(), wide_target.c_str(), fallback) != 0) {
            return true;
        }
        code = ::GetLastError();
    }
    set_error_from_native(err, static_cast<int>(code), "CreateSymbolicLinkW(" + link_path + ")");
    return false;
}

bool canonical_path(const std::string& path, std::string& out, Error& err) {
    const std::wstring native = to_native_path(path);
    HANDLE handle = ::CreateFileW(
        native.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        set_error_from_native(err, static_cast<int>(::GetLastError()),
                              "CreateFileW(" + path + ")");
        return false;
    }

    std::wstring buffer(1024, L'\0');
    for (;;) {
        const DWORD needed = ::GetFinalPathNameByHandleW(
            handle, &buffer[0], static_cast<DWORD>(buffer.size()),
            FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (needed == 0) {
            const DWORD code = ::GetLastError();
            ::CloseHandle(handle);
            set_error_from_native(err, static_cast<int>(code),
                                  "GetFinalPathNameByHandleW(" + path + ")");
            return false;
        }
        if (static_cast<std::size_t>(needed) < buffer.size()) {
            buffer.resize(needed);
            break;
        }
        buffer.resize(static_cast<std::size_t>(needed) + 1);
    }
    ::CloseHandle(handle);

    std::wstring result = buffer;
    if (result.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        result = L"\\\\" + result.substr(8);
    } else if (result.rfind(L"\\\\?\\", 0) == 0) {
        result = result.substr(4);
    }
    out = wide_to_utf8(result);
    return true;
}

// --- Diagnostics -----------------------------------------------------------

ErrorCode classify_native_error(int native_code) {
    switch (static_cast<DWORD>(native_code)) {
        case ERROR_SUCCESS:
            return ErrorCode::None;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
            return ErrorCode::NotFound;
        case ERROR_ACCESS_DENIED:
        case ERROR_PRIVILEGE_NOT_HELD:
            return ErrorCode::AccessDenied;
        case ERROR_ALREADY_EXISTS:
        case ERROR_FILE_EXISTS:
            return ErrorCode::AlreadyExists;
        case ERROR_DIRECTORY:
            return ErrorCode::NotADirectory;
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
        case ERROR_BUSY:
        case ERROR_NOT_READY:
        case ERROR_RETRY:
            return ErrorCode::Busy;
        case ERROR_OPERATION_ABORTED:
            return ErrorCode::Cancelled;
        case ERROR_INVALID_NAME:
        case ERROR_INVALID_PARAMETER:
        case ERROR_BAD_PATHNAME:
            return ErrorCode::InvalidArgument;
        case ERROR_TOO_MANY_OPEN_FILES:
            return ErrorCode::TooManyOpenFiles;
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:
            return ErrorCode::NoSpace;
        case ERROR_IO_DEVICE:
        case ERROR_CRC:
            return ErrorCode::IoError;
        case ERROR_NOT_SUPPORTED:
        case ERROR_INVALID_FUNCTION:
            return ErrorCode::Unsupported;
        default:
            return ErrorCode::Unknown;
    }
}

std::string native_error_message(int native_code) {
    return win32_message(static_cast<DWORD>(native_code));
}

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
    if (path.size() >= 3 && path[1] == ':' &&
        std::isalpha(static_cast<unsigned char>(path[0])) != 0 &&
        (path[2] == '\\' || path[2] == '/')) {
        return true;
    }
    if (path.size() >= 2 && ((path[0] == '\\' && path[1] == '\\') ||
                             (path[0] == '/' && path[1] == '/'))) {
        return true;
    }
    return !path.empty() && (path[0] == '\\' || path[0] == '/');
}

std::string normalize_path(const std::string& path) {
    if (path.empty()) {
        return std::string(".");
    }
    std::string text = path;
    for (char& ch : text) {
        if (ch == '/') {
            ch = '\\';
        }
    }

    std::string prefix;
    std::size_t i = 0;
    bool drive_relative = false;
    const bool unc = text.size() >= 2 && text[0] == '\\' && text[1] == '\\';
    const bool drive = text.size() >= 2 && text[1] == ':' &&
                       std::isalpha(static_cast<unsigned char>(text[0])) != 0;
    if (unc) {
        // \\server\share (or \\?\UNC\server\share) is the fixed root of a
        // UNC path; ".." cannot remove it.
        const std::string long_unc = "\\\\?\\UNC\\";
        const std::size_t server_start =
            text.rfind(long_unc, 0) == 0 ? long_unc.size() : 2;
        const std::size_t server_end = text.find('\\', server_start);
        if (server_end == std::string::npos) {
            prefix = text;
            i = text.size();
        } else {
            const std::size_t share_end = text.find('\\', server_end + 1);
            if (share_end == std::string::npos) {
                prefix = text;
                i = text.size();
            } else {
                prefix = text.substr(0, share_end);
                i = share_end + 1;
                if (prefix.rfind("\\\\?\\", 0) == 0 && prefix.size() >= 6 &&
                    prefix[5] == ':') {
                    // Keep the separator of a long-path drive root so
                    // "\\?\C:\" stays a root instead of becoming "\\?\C:".
                    prefix += '\\';
                }
            }
        }
    } else if (drive) {
        prefix = text.substr(0, 2);
        i = 2;
        if (i < text.size() && text[i] == '\\') {
            prefix += '\\';
            ++i;
        } else {
            // "C:foo" is relative to the current directory on drive C; keep
            // the colon form instead of silently turning it into "C:\foo".
            drive_relative = true;
        }
    } else if (!text.empty() && text[0] == '\\') {
        prefix = "\\";
        i = 1;
    }

    std::vector<std::string> parts;
    while (i <= text.size()) {
        std::size_t sep = text.find('\\', i);
        if (sep == std::string::npos) {
            sep = text.size();
        }
        const std::string part = text.substr(i, sep - i);
        if (!part.empty() && part != ".") {
            if (part == "..") {
                if (!parts.empty() && parts.back() != "..") {
                    parts.pop_back();
                } else if (prefix.empty() || drive_relative) {
                    parts.push_back(part);
                }
            } else {
                parts.push_back(part);
            }
        }
        if (sep == text.size()) {
            break;
        }
        i = sep + 1;
    }

    std::string result = prefix;
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (drive_relative && k == 0) {
            result += parts[k];
            continue;
        }
        if (!result.empty() && result.back() != '\\') {
            result += '\\';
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
    std::wstring wide = utf8_to_wide(path);
    if (wide.empty()) {
        return std::string();
    }
    for (wchar_t& ch : wide) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    const DWORD needed = ::GetFullPathNameW(wide.c_str(), 0, nullptr, nullptr);
    if (needed == 0) {
        return normalize_path(path);
    }
    std::wstring full(static_cast<std::size_t>(needed), L'\0');
    const DWORD written = ::GetFullPathNameW(wide.c_str(), needed, &full[0], nullptr);
    if (written == 0 || written >= needed) {
        return normalize_path(path);
    }
    full.resize(written);
    return normalize_path(wide_to_utf8(full));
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
    const char last = base.back();
    if (last == '\\' || last == '/') {
        return base + child;
    }
    return base + "\\" + child;
}

std::string path_parent(const std::string& path) {
    const std::string normalized = normalize_path(path);
    if (normalized == "." || normalized == "..") {
        return normalized;
    }
    if (normalized == "\\" ||
        (normalized.size() == 3 && normalized[1] == ':' && normalized[2] == '\\') ||
        (normalized.size() == 2 && normalized[1] == ':')) {
        return normalized;
    }
    if (normalized.size() >= 2 && normalized[0] == '\\' && normalized[1] == '\\') {
        const std::string long_unc = "\\\\?\\UNC\\";
        const std::size_t start =
            normalized.rfind(long_unc, 0) == 0 ? long_unc.size() : 2;
        const std::size_t server_end = normalized.find('\\', start);
        if (server_end == std::string::npos) {
            return normalized;
        }
        if (normalized.find('\\', server_end + 1) == std::string::npos) {
            return normalized;
        }
    }
    const std::size_t slash = normalized.find_last_of('\\');
    if (slash == std::string::npos) {
        return std::string(".");
    }
    if (slash == 0) {
        return std::string("\\");
    }
    if (slash == 2 && normalized.size() > 2 && normalized[1] == ':') {
        return normalized.substr(0, 3);
    }
    if (slash == 6 && normalized.rfind("\\\\?\\", 0) == 0 &&
        normalized[5] == ':') {
        return normalized.substr(0, 7);
    }
    return normalized.substr(0, slash);
}

std::string path_filename(const std::string& path) {
    const std::string normalized = normalize_path(path);
    if (normalized == "." || normalized == ".." || normalized == "\\") {
        return normalized;
    }
    const std::size_t slash = normalized.find_last_of('\\');
    if (slash == std::string::npos) {
        return normalized;
    }
    return normalized.substr(slash + 1);
}

}  // namespace pal
}  // namespace dynacopy
