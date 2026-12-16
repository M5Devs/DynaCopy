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

#include <cctype>
#include <cstdint>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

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
    std::wstring wide = utf8_to_wide(path);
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
    if (ticks < kFiletimeUnixEpoch) {
        seconds = 0;
        nanos = 0;
        return;
    }
    const std::uint64_t since = ticks - kFiletimeUnixEpoch;
    seconds = static_cast<std::int64_t>(since / 10000000ULL);
    nanos = static_cast<std::uint32_t>((since % 10000000ULL) * 100ULL);
}

FILETIME unix_to_filetime(std::int64_t seconds, std::uint32_t nanos) {
    const std::uint64_t ticks = kFiletimeUnixEpoch +
                                static_cast<std::uint64_t>(seconds) * 10000000ULL +
                                static_cast<std::uint64_t>(nanos / 100);
    FILETIME ft;
    ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFFULL);
    ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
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
    std::wstring search = native;
    if (search.empty() || search.back() != L'\\') {
        search += L'\\';
    }
    search += L'*';

    std::unique_ptr<DirReader> reader(new DirReader());
    reader->impl_.reset(new Impl());
    reader->impl_->search_path = search;
    reader->impl_->handle = ::FindFirstFileExW(
        search.c_str(), FindExInfoBasic, &reader->impl_->data, FindExSearchNameMatch,
        nullptr, FIND_FIRST_EX_LARGE_FETCH);

    if (reader->impl_->handle == INVALID_HANDLE_VALUE) {
        const DWORD code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND) {
            // Directory exists but is empty.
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
        set_error_from_native(err, static_cast<int>(::GetLastError()), "SetEndOfFile");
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
        set_error_from_native(err, static_cast<int>(::GetLastError()), "SetEndOfFile");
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
    if (normalized.size() >= 2 && normalized[1] == ':' &&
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

bool path_exists(const std::string& path) {
    const std::wstring native = to_native_path(path);
    return ::GetFileAttributesW(native.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool is_directory(const std::string& path) {
    const std::wstring native = to_native_path(path);
    const DWORD attributes = ::GetFileAttributesW(native.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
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
    const bool unc = text.size() >= 2 && text[0] == '\\' && text[1] == '\\';
    const bool drive = text.size() >= 2 && text[1] == ':' &&
                       std::isalpha(static_cast<unsigned char>(text[0])) != 0;
    if (unc) {
        prefix = "\\\\";
        i = 2;
    } else if (drive) {
        prefix = text.substr(0, 2);
        i = 2;
        if (i < text.size() && text[i] == '\\') {
            prefix += '\\';
            ++i;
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
                if (!parts.empty()) {
                    parts.pop_back();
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
        if (k > 0) {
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
    std::wstring wide = utf8_to_wide(path);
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
    return wide_to_utf8(full);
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
