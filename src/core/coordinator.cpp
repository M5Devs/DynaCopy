// DynaCopy - ultra-fast cross-platform file copy engine
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copy orchestration: walk the source tree with the PAL, recreate the
// directory structure at the destination, dispatch per-file copy tasks to a
// thread pool, and aggregate statistics.

#include "dynacopy/coordinator.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "dynacopy/buffer_pool.h"
#include "dynacopy/platform.h"
#include "dynacopy/thread_pool.h"

namespace dynacopy {
namespace {

constexpr std::size_t kMaxRecordedErrors = 1000;

struct SharedState {
    std::atomic<std::uint64_t> files_copied{0};
    std::atomic<std::uint64_t> files_failed{0};
    std::atomic<std::uint64_t> files_skipped{0};
    std::atomic<std::uint64_t> dirs_created{0};
    std::atomic<std::uint64_t> bytes_copied{0};
    std::atomic<std::uint64_t> other_errors{0};

    std::mutex error_mutex;
    std::vector<std::string> errors;

    void record_error(const std::string& message) {
        std::lock_guard<std::mutex> lock(error_mutex);
        if (errors.size() < kMaxRecordedErrors) {
            errors.push_back(message);
        }
    }
};

struct DirectoryTimestamp {
    std::string path;
    FileTimes times;
};

#if defined(_WIN32)
std::string ascii_lower(std::string text) {
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return text;
}
#endif

/// True when @p child is strictly inside @p parent (both normalised).
bool is_within(const std::string& child, const std::string& parent) {
    std::string c = child;
    std::string p = parent;
#if defined(_WIN32)
    c = ascii_lower(c);
    p = ascii_lower(p);
#endif
    if (c.size() <= p.size() || c.compare(0, p.size(), p) != 0) {
        return false;
    }
    const char boundary = c[p.size()];
    return boundary == '/' || boundary == '\\';
}

/// Copies a single regular file. Returns true on success.
bool copy_one_file(const std::string& source,
                   const std::string& destination,
                   const DirEntry& info,
                   AlignedBufferPool& pool,
                   bool preserve_timestamps,
                   bool overwrite,
                   SharedState& shared) {
    if (!overwrite && pal::path_exists(destination)) {
        shared.files_skipped.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    Error err;
    pal::FileHandle input = pal::open_file(source, pal::OpenMode::Read, err);
    if (!input.valid()) {
        shared.record_error(err.message.empty() ? source : err.message);
        shared.files_failed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    err.clear();
    pal::FileHandle output = pal::open_file(destination, pal::OpenMode::WriteCreateTruncate, err);
    if (!output.valid()) {
        shared.record_error(err.message.empty() ? destination : err.message);
        shared.files_failed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    // Pre-allocation is an optimisation only; failure is not fatal because
    // ordinary writes extend the file as needed.
    if (info.size > 0) {
        Error alloc_err;
        output.preallocate(info.size, alloc_err);
    }

    std::uint64_t copied = 0;
    bool ok = true;

    // Always read to EOF rather than trusting the scanned size: a file may
    // have grown (or shrunk) between enumeration and this task. Empty files
    // simply observe an immediate EOF.
    AlignedBufferPool::Block block = pool.acquire();
    if (!block) {
        shared.record_error("buffer pool exhausted for " + source);
        ok = false;
    } else {
        const std::size_t capacity = block.size();
        char* base = static_cast<char*>(block.data());
        for (;;) {
            err.clear();
            const std::int64_t got = input.read(base, capacity, err);
            if (got < 0) {
                shared.record_error(err.message.empty() ? source : err.message);
                ok = false;
                break;
            }
            if (got == 0) {
                break;
            }
            std::int64_t offset = 0;
            while (offset < got) {
                err.clear();
                const std::int64_t put =
                    output.write(base + offset, static_cast<std::size_t>(got - offset), err);
                if (put <= 0) {
                    shared.record_error(err.message.empty() ? destination : err.message);
                    ok = false;
                    break;
                }
                offset += put;
            }
            if (!ok) {
                break;
            }
            copied += static_cast<std::uint64_t>(got);
        }
    }

    if (ok && copied != info.size) {
        Error resize_err;
        output.truncate(copied, resize_err);
    }

    output.reset();
    input.reset();

    if (!ok) {
        Error cleanup_err;
        pal::remove_file(destination, cleanup_err);
        shared.files_failed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    if (preserve_timestamps) {
        Error time_err;
        if (!pal::set_file_times(destination, FileTimes::from_entry(info), time_err)) {
            shared.record_error(time_err.message.empty() ? destination : time_err.message);
        }
    }

    shared.files_copied.fetch_add(1, std::memory_order_relaxed);
    shared.bytes_copied.fetch_add(copied, std::memory_order_relaxed);
    return true;
}

void populate_stats(const SharedState& shared, double elapsed, CopyStats& stats) {
    stats.files_copied = shared.files_copied.load(std::memory_order_relaxed);
    stats.files_failed = shared.files_failed.load(std::memory_order_relaxed);
    stats.files_skipped = shared.files_skipped.load(std::memory_order_relaxed);
    stats.dirs_created = shared.dirs_created.load(std::memory_order_relaxed);
    stats.bytes_copied = shared.bytes_copied.load(std::memory_order_relaxed);
    stats.elapsed_seconds = elapsed;
    stats.errors = shared.errors;
}

}  // namespace

CopyCoordinator::CopyCoordinator(CopyOptions options) : options_(options) {}

CopyCoordinator::~CopyCoordinator() = default;

bool CopyCoordinator::copy_tree(const std::string& source,
                                const std::string& destination,
                                CopyStats& stats) {
    stats = CopyStats{};
    const auto started = std::chrono::steady_clock::now();

    const std::string src_root = pal::absolute_path(source);
    const std::string dst_root = pal::absolute_path(destination);

    if (!pal::is_directory(src_root)) {
        stats.errors.push_back("source is not a directory: " + src_root);
        return false;
    }
    if (src_root == dst_root || is_within(dst_root, src_root)) {
        stats.errors.push_back("destination must not be the source or inside it: " + dst_root);
        return false;
    }

    Error err;
    if (!pal::create_directories(dst_root, err)) {
        stats.errors.push_back(err.message.empty() ? dst_root : err.message);
        return false;
    }

    const std::size_t thread_count =
        options_.threads == 0 ? default_thread_count() : static_cast<std::size_t>(options_.threads);
    const std::size_t buffer_count =
        options_.buffer_count == 0 ? std::max<std::size_t>(4, thread_count) : options_.buffer_count;

    SharedState shared;
    std::vector<DirectoryTimestamp> directory_times;
    AlignedBufferPool pool(options_.buffer_size, buffer_count);
    ThreadPool workers(thread_count);

    // Record the root's timestamps; it is restored last, after its children.
    {
        DirEntry root_info;
        Error info_err;
        if (pal::get_file_info(src_root, root_info, info_err) && options_.preserve_timestamps) {
            DirectoryTimestamp entry;
            entry.path = dst_root;
            entry.times = FileTimes::from_entry(root_info);
            directory_times.push_back(std::move(entry));
        }
    }

    struct Frame {
        std::string source;
        std::string destination;
    };
    std::vector<Frame> stack;
    stack.push_back(Frame{src_root, dst_root});

    while (!stack.empty()) {
        Frame frame = std::move(stack.back());
        stack.pop_back();

        Error open_err;
        std::unique_ptr<pal::DirReader> reader = pal::DirReader::open(frame.source, open_err);
        if (!reader) {
            shared.record_error(open_err.message.empty() ? frame.source : open_err.message);
            shared.other_errors.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        DirEntry entry;
        Error read_err;
        while (reader->next(entry, read_err)) {
            const std::string src_child = pal::path_join(frame.source, entry.name);
            const std::string dst_child = pal::path_join(frame.destination, entry.name);

            switch (entry.type) {
                case FileType::Directory: {
                    Error mkdir_err;
                    if (!pal::create_directory(dst_child, mkdir_err)) {
                        shared.record_error(mkdir_err.message.empty() ? dst_child : mkdir_err.message);
                        shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                        break;
                    }
                    shared.dirs_created.fetch_add(1, std::memory_order_relaxed);
                    if (options_.preserve_timestamps) {
                        DirectoryTimestamp record;
                        record.path = dst_child;
                        record.times = FileTimes::from_entry(entry);
                        directory_times.push_back(std::move(record));
                    }
                    stack.push_back(Frame{src_child, dst_child});
                    break;
                }
                case FileType::Regular: {
                    const bool preserve = options_.preserve_timestamps;
                    const bool overwrite = options_.overwrite;
                    workers.submit([&pool, &shared, src_child, dst_child, entry, preserve,
                                    overwrite] {
                        copy_one_file(src_child, dst_child, entry, pool, preserve, overwrite,
                                      shared);
                    });
                    break;
                }
                case FileType::Symlink:
                case FileType::Other:
                    shared.files_skipped.fetch_add(1, std::memory_order_relaxed);
                    break;
            }
        }
        if (read_err) {
            shared.record_error(read_err.message.empty() ? frame.source : read_err.message);
            shared.other_errors.fetch_add(1, std::memory_order_relaxed);
        }
    }

    workers.wait_idle();

    // Restore directory timestamps deepest-first so creating children does not
    // invalidate a parent's mtime.
    if (options_.preserve_timestamps) {
        for (auto it = directory_times.rbegin(); it != directory_times.rend(); ++it) {
            Error time_err;
            if (!pal::set_file_times(it->path, it->times, time_err)) {
                shared.record_error(time_err.message.empty() ? it->path : time_err.message);
            }
        }
    }

    const auto finished = std::chrono::steady_clock::now();
    const std::chrono::duration<double> elapsed = finished - started;
    populate_stats(shared, elapsed.count(), stats);

    return stats.files_failed == 0 && shared.other_errors.load() == 0;
}

}  // namespace dynacopy
