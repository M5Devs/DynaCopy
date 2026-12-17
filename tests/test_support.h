// DynaCopy - shared test helpers and a tiny assertion framework.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DYNACOPY_TEST_SUPPORT_H
#define DYNACOPY_TEST_SUPPORT_H

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "dynacopy/platform.h"
#include "dynacopy/types.h"

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace dctest {

inline int& failure_count() {
    static int count = 0;
    return count;
}

inline void fail(const char* file, int line, const std::string& what) {
    std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, what.c_str());
    ++failure_count();
}

inline void check(bool condition, const char* file, int line, const char* expr) {
    if (!condition) {
        fail(file, line, expr);
    }
}

inline void check_eq(long long a, long long b, const char* file, int line,
                     const char* ea, const char* eb) {
    if (a != b) {
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s == %s (%lld vs %lld)", ea, eb, a, b);
        fail(file, line, buffer);
    }
}

inline void check_str(const std::string& a, const std::string& b, const char* file, int line,
                      const char* ea, const char* eb) {
    if (a != b) {
        fail(file, line, std::string(ea) + " == " + eb + " (\"" + a + "\" vs \"" + b + "\")");
    }
}

}  // namespace dctest

#define CHECK(cond) ::dctest::check(static_cast<bool>(cond), __FILE__, __LINE__, #cond)
#define CHECK_EQ(a, b)                                                                  \
    ::dctest::check_eq(static_cast<long long>(a), static_cast<long long>(b), __FILE__,   \
                       __LINE__, #a, #b)
#define CHECK_STR(a, b) ::dctest::check_str((a), (b), __FILE__, __LINE__, #a, #b)
#define REQUIRE(cond)                                                                   \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            ::dctest::fail(__FILE__, __LINE__, std::string("required: ") + #cond);       \
            std::fprintf(stderr, "  aborting test\n");                                  \
            return 1;                                                                   \
        }                                                                               \
    } while (0)
#define TEST_BEGIN(name) std::printf("[ RUN  ] %s\n", name)
#define TEST_END(name)                                                                  \
    do {                                                                                \
        if (::dctest::failure_count() == 0) {                                           \
            std::printf("[ PASS ] %s\n", name);                                         \
            return 0;                                                                   \
        }                                                                               \
        std::printf("[ FAIL ] %s (%d failure(s))\n", name, ::dctest::failure_count());   \
        return 1;                                                                       \
    } while (0)

namespace dctest {

// --- Temporary directories -------------------------------------------------

#if defined(_WIN32)
inline std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                             static_cast<int>(wide.size()), nullptr, 0,
                                             nullptr, nullptr);
    if (needed <= 0) {
        return std::string();
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), &out[0],
                          needed, nullptr, nullptr);
    return out;
}
#endif

inline std::string make_temp_dir(const std::string& tag) {
#if defined(_WIN32)
    wchar_t base[MAX_PATH + 1] = {0};
    const DWORD length = ::GetTempPathW(MAX_PATH + 1, base);
    if (length == 0 || length > static_cast<DWORD>(MAX_PATH)) {
        return std::string();
    }
    std::wstring root(base, static_cast<std::size_t>(length));
    std::wstring tag_wide;
    tag_wide.reserve(tag.size());
    for (char ch : tag) {
        tag_wide.push_back(static_cast<wchar_t>(static_cast<unsigned char>(ch)));
    }
    for (unsigned attempt = 0; attempt < 1000; ++attempt) {
        std::wstring candidate = root + L"dynacopy_" + tag_wide + L"_" +
                                 std::to_wstring(::GetCurrentProcessId()) + L"_" +
                                 std::to_wstring(::GetTickCount64()) + L"_" +
                                 std::to_wstring(attempt);
        if (::CreateDirectoryW(candidate.c_str(), nullptr) != 0) {
            return wide_to_utf8(candidate);
        }
        if (::GetLastError() != ERROR_ALREADY_EXISTS) {
            return std::string();
        }
    }
    return std::string();
#else
    std::string templ = "/tmp/dynacopy_" + tag + "_XXXXXX";
    std::vector<char> buffer(templ.begin(), templ.end());
    buffer.push_back('\0');
    char* result = ::mkdtemp(buffer.data());
    return result != nullptr ? std::string(result) : std::string();
#endif
}

inline void remove_tree(const std::string& path) {
    dynacopy::DirEntry info;
    dynacopy::Error info_err;
    if (dynacopy::pal::get_file_info(path, info, info_err) &&
        info.type != dynacopy::FileType::Directory) {
        // Never follow symlinks here: unlinking the link must not touch its
        // target (which may live outside the temporary tree).
        dynacopy::Error remove_err;
        if (!dynacopy::pal::remove_file(path, remove_err)) {
            dynacopy::Error dir_err;
            dynacopy::pal::remove_directory(path, dir_err);
        }
        return;
    }

    dynacopy::Error err;
    std::unique_ptr<dynacopy::pal::DirReader> reader =
        dynacopy::pal::DirReader::open(path, err);
    if (reader) {
        dynacopy::DirEntry entry;
        dynacopy::Error next_err;
        while (reader->next(entry, next_err)) {
            const std::string child = dynacopy::pal::path_join(path, entry.name);
            remove_tree(child);
        }
        reader->close();
        dynacopy::Error dir_err;
        dynacopy::pal::remove_directory(path, dir_err);
        return;
    }
    dynacopy::Error file_err;
    if (!dynacopy::pal::remove_file(path, file_err)) {
        dynacopy::Error dir_err;
        dynacopy::pal::remove_directory(path, dir_err);
    }
}

// --- File helpers ----------------------------------------------------------

inline bool write_all(dynacopy::pal::FileHandle& handle, const void* data, std::size_t size) {
    const char* bytes = static_cast<const char*>(data);
    std::size_t offset = 0;
    while (offset < size) {
        dynacopy::Error err;
        const std::int64_t put = handle.write(bytes + offset, size - offset, err);
        if (put <= 0) {
            return false;
        }
        offset += static_cast<std::size_t>(put);
    }
    return true;
}

inline bool write_file(const std::string& path, const void* data, std::size_t size) {
    dynacopy::Error err;
    dynacopy::pal::FileHandle handle =
        dynacopy::pal::open_file(path, dynacopy::pal::OpenMode::WriteCreateTruncate, err);
    if (!handle.valid()) {
        return false;
    }
    const bool ok = write_all(handle, data, size);
    handle.reset();
    return ok;
}

inline bool write_file(const std::string& path, const std::string& text) {
    return write_file(path, text.data(), text.size());
}

inline std::string read_file(const std::string& path) {
    std::string out;
    dynacopy::Error err;
    dynacopy::pal::FileHandle handle =
        dynacopy::pal::open_file(path, dynacopy::pal::OpenMode::Read, err);
    if (!handle.valid()) {
        return out;
    }
    std::vector<char> buffer(64 * 1024);
    for (;;) {
        dynacopy::Error read_err;
        const std::int64_t got = handle.read(buffer.data(), buffer.size(), read_err);
        if (got <= 0) {
            break;
        }
        out.append(buffer.data(), static_cast<std::size_t>(got));
    }
    return out;
}

/// Creates a file of @p size bytes filled with a deterministic byte stream.
inline bool make_file(const std::string& path, std::uint64_t size, std::uint64_t seed) {
    dynacopy::Error err;
    dynacopy::pal::FileHandle handle =
        dynacopy::pal::open_file(path, dynacopy::pal::OpenMode::WriteCreateTruncate, err);
    if (!handle.valid()) {
        return false;
    }
    std::vector<char> buffer(64 * 1024);
    std::uint64_t state = seed == 0 ? 1 : seed;
    std::uint64_t remaining = size;
    while (remaining > 0) {
        const std::size_t chunk = static_cast<std::size_t>(
            std::min<std::uint64_t>(buffer.size(), remaining));
        for (std::size_t i = 0; i < chunk; ++i) {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            buffer[i] = static_cast<char>(state >> 33);
        }
        if (!write_all(handle, buffer.data(), chunk)) {
            handle.reset();
            return false;
        }
        remaining -= chunk;
    }
    handle.reset();
    return true;
}

inline bool set_mtime(const std::string& path, std::int64_t seconds, std::uint32_t nanos = 0) {
    dynacopy::FileTimes times;
    times.atime_sec = seconds;
    times.atime_nsec = nanos;
    times.mtime_sec = seconds;
    times.mtime_nsec = nanos;
    dynacopy::Error err;
    return dynacopy::pal::set_file_times(path, times, err);
}

inline bool make_symlink(const std::string& target, const std::string& link_path) {
#if defined(_WIN32)
    (void)target;
    (void)link_path;
    return false;  // Requires SeCreateSymbolicLinkPrivilege.
#else
    return ::symlink(target.c_str(), link_path.c_str()) == 0;
#endif
}

// --- Tree inspection -------------------------------------------------------

inline void collect_tree(const std::string& root, const std::string& prefix,
                         std::vector<std::string>& out) {
    dynacopy::Error err;
    std::unique_ptr<dynacopy::pal::DirReader> reader =
        dynacopy::pal::DirReader::open(root, err);
    if (!reader) {
        return;
    }
    dynacopy::DirEntry entry;
    dynacopy::Error next_err;
    while (reader->next(entry, next_err)) {
        const std::string relative = prefix.empty() ? entry.name : prefix + "/" + entry.name;
        if (entry.type == dynacopy::FileType::Directory) {
            out.push_back(relative + "/");
            collect_tree(dynacopy::pal::path_join(root, entry.name), relative, out);
        } else {
            out.push_back(relative);
        }
    }
}

inline std::vector<std::string> list_tree(const std::string& root) {
    std::vector<std::string> entries;
    collect_tree(root, std::string(), entries);
    std::sort(entries.begin(), entries.end());
    return entries;
}

inline std::string strip_dir_marker(const std::string& relative) {
    if (!relative.empty() && relative.back() == '/') {
        return relative.substr(0, relative.size() - 1);
    }
    return relative;
}

/// Compares structure, file contents, sizes and (optionally) modification
/// times of two trees. On mismatch fills @p message and returns false.
inline bool verify_trees_equal(const std::string& source, const std::string& destination,
                               bool compare_mtime, std::string& message) {
    const std::vector<std::string> src_entries = list_tree(source);
    const std::vector<std::string> dst_entries = list_tree(destination);
    if (src_entries != dst_entries) {
        message = "directory structure differs (";
        message += std::to_string(src_entries.size());
        message += " vs ";
        message += std::to_string(dst_entries.size());
        message += " entries)";
        for (const std::string& entry : src_entries) {
            if (std::find(dst_entries.begin(), dst_entries.end(), entry) == dst_entries.end()) {
                message += "\n    missing at destination: " + entry;
            }
        }
        for (const std::string& entry : dst_entries) {
            if (std::find(src_entries.begin(), src_entries.end(), entry) == src_entries.end()) {
                message += "\n    extra at destination: " + entry;
            }
        }
        return false;
    }

    for (const std::string& relative : src_entries) {
        const std::string clean = strip_dir_marker(relative);
        const std::string src_path = dynacopy::pal::path_join(source, clean);
        const std::string dst_path = dynacopy::pal::path_join(destination, clean);

        dynacopy::DirEntry src_info;
        dynacopy::DirEntry dst_info;
        dynacopy::Error err;
        if (!dynacopy::pal::get_file_info(src_path, src_info, err)) {
            message = "cannot stat source " + src_path;
            return false;
        }
        err.clear();
        if (!dynacopy::pal::get_file_info(dst_path, dst_info, err)) {
            message = "cannot stat destination " + dst_path;
            return false;
        }
        if (src_info.type != dst_info.type) {
            message = "type mismatch for " + relative;
            return false;
        }
        if (src_info.type == dynacopy::FileType::Regular) {
            if (src_info.size != dst_info.size) {
                message = "size mismatch for " + relative;
                return false;
            }
            if (read_file(src_path) != read_file(dst_path)) {
                message = "content mismatch for " + relative;
                return false;
            }
        }
        if (compare_mtime && src_info.mtime_sec != dst_info.mtime_sec) {
            message = "mtime mismatch for " + relative + " (" +
                      std::to_string(src_info.mtime_sec) + " vs " +
                      std::to_string(dst_info.mtime_sec) + ")";
            return false;
        }
    }
    return true;
}

inline std::uint64_t total_regular_bytes(const std::string& root) {
    std::uint64_t total = 0;
    const std::vector<std::string> entries = list_tree(root);
    for (const std::string& relative : entries) {
        if (!relative.empty() && relative.back() == '/') {
            continue;
        }
        dynacopy::DirEntry info;
        dynacopy::Error err;
        if (dynacopy::pal::get_file_info(dynacopy::pal::path_join(root, relative), info, err)) {
            total += info.size;
        }
    }
    return total;
}

}  // namespace dctest

#endif  // DYNACOPY_TEST_SUPPORT_H
