// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// High-level copy orchestration: scan -> create tree -> dispatch -> collect.

#ifndef DYNACOPY_COORDINATOR_H
#define DYNACOPY_COORDINATOR_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dynacopy/types.h"

namespace dynacopy {

enum class CopyState {
    Idle,
    Running,
    Paused,
    Cancelling,
    Cancelled,
    Completed,
    Failed
};

inline const char* to_string(CopyState state) {
    switch (state) {
        case CopyState::Idle:       return "idle";
        case CopyState::Running:    return "running";
        case CopyState::Paused:     return "paused";
        case CopyState::Cancelling: return "cancelling";
        case CopyState::Cancelled:  return "cancelled";
        case CopyState::Completed:  return "completed";
        case CopyState::Failed:     return "failed";
    }
    return "unknown";
}

/// Cheap, mostly lock-free view of copy progress. The only lock taken is a
/// short one to copy the current file name; counters are atomics.
struct ProgressSnapshot {
    CopyState state = CopyState::Idle;
    std::string current_file;
    std::uint64_t current_file_bytes = 0;
    std::uint64_t current_file_size = 0;
    std::uint64_t bytes_copied = 0;
    std::uint64_t total_bytes = 0;   ///< Discovered so far (grows during scan).
    std::uint64_t bytes_skipped = 0;
    std::uint64_t files_copied = 0;
    std::uint64_t files_total = 0;   ///< Discovered so far.
    std::uint64_t files_skipped = 0;
    std::uint64_t files_failed = 0;
    std::uint64_t files_deleted = 0;
    std::uint64_t files_verified = 0;
    double bytes_per_second = 0.0;
    unsigned active_workers = 0;
    double elapsed_seconds = 0.0;
};

using ProgressCallback = std::function<void(const ProgressSnapshot&)>;

/// Fine-grained transfer events for a GUI log drawer. Events may be emitted
/// from worker threads; callbacks must be thread-safe.
enum class CopyEventType {
    Copied,
    Skipped,
    Failed,
    Verified,
    Deleted,
    Moved,
    Retry,
    Error
};

struct CopyEvent {
    CopyEventType type = CopyEventType::Error;
    std::string path;
    std::string message;
};

using CopyEventCallback = std::function<void(const CopyEvent&)>;

struct CopyOptions {
    /// Worker threads. 0 selects hardware concurrency.
    unsigned threads = 0;
    /// Size of each pooled I/O buffer in bytes (rounded up to page size).
    std::size_t buffer_size = 1u << 20;  // 1 MiB
    /// Number of pooled buffers. 0 derives a value from the thread count.
    std::size_t buffer_count = 0;
    /// Restore access/modification times on files and directories.
    bool preserve_timestamps = true;
    /// Overwrite existing destination files.
    bool overwrite = true;
    /// Additional attempts for transient (sharing/lock) errors.
    unsigned retries = 3;
    /// Delay between attempts, in milliseconds.
    unsigned retry_wait_ms = 500;
    /// Symlink policy (Skip / CopyLink / Dereference).
    SymlinkPolicy symlinks = default_symlink_policy();
    /// Files at or above this size may use the platform fast path.
    std::size_t fast_path_threshold = 4u << 20;
    /// Allow copy_file_range / fcopyfile / unbuffered overlapped I/O.
    bool enable_fast_path = true;
    /// Skip files whose destination has the same size and an equal/newer mtime.
    bool sync = false;
    /// sync + delete destination entries absent from the source (filter-aware).
    bool mirror = false;
    /// Delete each source file/directory only after its copy succeeds.
    bool move = false;
    /// Hash source and destination after each copy and fail on mismatch.
    bool verify = false;
    /// Scan, filter and plan without creating, modifying or deleting anything.
    bool dry_run = false;
    /// Repeatable exclude globs. Excluded destination entries are preserved by
    /// mirror mode.
    std::vector<std::string> excludes;
    /// Repeatable include globs. A non-empty list is a whitelist; entries not
    /// matching it are preserved by mirror mode.
    std::vector<std::string> includes;
    /// Optional fine-grained event sink for GUI logs. Called from worker and
    /// scanning threads; keep the callback thread-safe and non-blocking.
    CopyEventCallback event_callback;
};

struct CopyStats {
    /// In dry-run mode, copy/delete counters report planned actions.
    std::uint64_t files_copied = 0;
    std::uint64_t files_failed = 0;
    std::uint64_t files_skipped = 0;  ///< Filtered, no-overwrite or sync-skipped.
    std::uint64_t dirs_created = 0;
    std::uint64_t dirs_deleted = 0;   ///< Destination extras removed by mirror.
    std::uint64_t symlinks_copied = 0;
    std::uint64_t symlinks_skipped = 0;
    std::uint64_t files_deleted = 0;  ///< Mirror extras plus moved source files.
    std::uint64_t files_verified = 0;
    std::uint64_t bytes_copied = 0;
    std::uint64_t bytes_skipped = 0;
    std::uint64_t files_total = 0;
    std::uint64_t bytes_total = 0;
    double elapsed_seconds = 0.0;
    bool cancelled = false;
    std::vector<std::string> errors;
};

class CopyCoordinator {
public:
    explicit CopyCoordinator(CopyOptions options = CopyOptions{});
    ~CopyCoordinator();

    CopyCoordinator(const CopyCoordinator&) = delete;
    CopyCoordinator& operator=(const CopyCoordinator&) = delete;

    const CopyOptions& options() const { return options_; }

    /// Installs a progress callback. It is invoked from a dedicated reporter
    /// thread roughly every 100 ms while a copy is active, plus once at the
    /// end. Passing an empty function disables reporting.
    void set_progress_callback(ProgressCallback callback);

    /// Requests that workers pause before their next chunk. Safe to call from
    /// any thread. A pause requested before copy_tree() starts the copy paused.
    void pause();
    /// Resumes a paused copy.
    void resume();
    /// Requests cancellation. Blocking waits and chunk loops observe it
    /// promptly; copy_tree() then returns false.
    void cancel();

    bool cancelled() const;
    CopyState state() const;
    ProgressSnapshot progress() const;

    /// Recursively copies @p source into @p destination, populating @p stats.
    /// Returns true only when the copy completed without failures.
    bool copy_tree(const std::string& source,
                   const std::string& destination,
                   CopyStats& stats);

    /// Copies or moves a batch of sources into @p destination, preserving each
    /// source's top-level name (the file-manager multi-selection pattern).
    /// Directory sources are copied as destination/<source-name>; regular-file
    /// and symlink sources are copied as destination/<source-name>. Statistics
    /// are aggregated across the whole batch.
    bool copy_paths(const std::vector<std::string>& sources,
                    const std::string& destination,
                    CopyStats& stats);

private:
    struct Control;

    bool copy_single_file(const std::string& source,
                          const std::string& destination,
                          const DirEntry& source_info,
                          CopyStats& stats);

    CopyOptions options_;
    std::unique_ptr<Control> control_;
};

}  // namespace dynacopy

#endif  // DYNACOPY_COORDINATOR_H
