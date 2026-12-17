// DynaCopy - ultra-fast cross-platform file copy engine
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copy orchestration: walk the source tree with the PAL, recreate the
// directory structure at the destination, dispatch per-file copy tasks to a
// thread pool, and aggregate statistics. Also owns the pause/resume/cancel
// control block and the progress reporter.

#include "dynacopy/coordinator.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "dynacopy/buffer_pool.h"
#include "dynacopy/filter.h"
#include "dynacopy/hash.h"
#include "dynacopy/platform.h"
#include "dynacopy/retry.h"
#include "dynacopy/thread_pool.h"

namespace dynacopy {

struct CopyCoordinator::Control {
    std::atomic<CopyState> state{CopyState::Idle};
    std::atomic<bool> cancel{false};

    std::mutex pause_mutex;
    std::condition_variable pause_cv;
    bool paused = false;  // guarded by pause_mutex

    std::atomic<std::uint64_t> bytes{0};
    std::atomic<std::uint64_t> total_bytes{0};
    std::atomic<std::uint64_t> bytes_skipped{0};
    std::atomic<std::uint64_t> files_copied{0};
    std::atomic<std::uint64_t> files_total{0};
    std::atomic<std::uint64_t> files_skipped{0};
    std::atomic<std::uint64_t> files_failed{0};
    std::atomic<std::uint64_t> files_deleted{0};
    std::atomic<std::uint64_t> files_verified{0};
    std::atomic<unsigned> active_workers{0};
    std::atomic<std::uint64_t> current_file_bytes{0};
    std::atomic<std::uint64_t> current_file_size{0};
    std::atomic<double> speed{0.0};
    std::chrono::steady_clock::time_point started{};
    std::chrono::steady_clock::time_point finished{};  // guarded by current_mutex

    mutable std::mutex current_mutex;
    std::string current_file;

    std::mutex callback_mutex;
    ProgressCallback callback;

    /// Blocks while paused. Returns false if cancellation was requested.
    bool pause_gate() {
        std::unique_lock<std::mutex> lock(pause_mutex);
        pause_cv.wait(lock, [this] { return !paused || cancel.load(); });
        return !cancel.load();
    }

    bool is_cancelled() const {
        const CopyState current = state.load();
        return cancel.load() || current == CopyState::Cancelling ||
               current == CopyState::Cancelled;
    }
};

namespace {

constexpr std::size_t kMaxRecordedErrors = 1000;

struct SharedState {
    std::atomic<std::uint64_t> files_copied{0};
    std::atomic<std::uint64_t> files_failed{0};
    std::atomic<std::uint64_t> files_skipped{0};
    std::atomic<std::uint64_t> dirs_created{0};
    std::atomic<std::uint64_t> dirs_deleted{0};
    std::atomic<std::uint64_t> symlinks_copied{0};
    std::atomic<std::uint64_t> symlinks_skipped{0};
    std::atomic<std::uint64_t> files_deleted{0};
    std::atomic<std::uint64_t> files_verified{0};
    std::atomic<std::uint64_t> bytes_copied{0};
    std::atomic<std::uint64_t> bytes_skipped{0};
    std::atomic<std::uint64_t> other_errors{0};

    mutable std::mutex error_mutex;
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

std::string canonical_key(const std::string& path) {
    std::string canonical;
    Error err;
    std::string key = pal::canonical_path(path, canonical, err) ? canonical : path;
#if defined(_WIN32)
    key = ascii_lower(key);
#endif
    return key;
}

/// True when @p child is strictly inside @p parent (both normalised).
bool is_within(const std::string& child, const std::string& parent) {
    std::string c = child;
    std::string p = parent;
#if defined(_WIN32)
    c = ascii_lower(c);
    p = ascii_lower(p);
#endif
    if (c == p) {
        return true;
    }
    if (c.size() <= p.size() || c.compare(0, p.size(), p) != 0) {
        return false;
    }
    if (!p.empty() && (p.back() == '/' || p.back() == '\\')) {
        // The parent is a filesystem root ("/" or "C:\"); every child is inside.
        return true;
    }
    const char boundary = c[p.size()];
    return boundary == '/' || boundary == '\\';
}

std::string relative_key(std::string relative) {
    for (char& ch : relative) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    while (relative.rfind("./", 0) == 0) {
        relative.erase(0, 2);
    }
    while (!relative.empty() && relative.front() == '/') {
        relative.erase(relative.begin());
    }
    while (!relative.empty() && relative.back() == '/') {
        relative.pop_back();
    }
#if defined(_WIN32)
    relative = ascii_lower(relative);
#endif
    return relative;
}

bool same_or_newer_mtime(const DirEntry& destination, const DirEntry& source) {
    if (destination.mtime_sec != source.mtime_sec) {
        return destination.mtime_sec > source.mtime_sec;
    }
    return destination.mtime_nsec >= source.mtime_nsec;
}

bool sync_skip_candidate(const std::string& destination, const DirEntry& source) {
    DirEntry info;
    Error err;
    return pal::get_file_info(destination, info, err) &&
           info.type == FileType::Regular && info.size == source.size &&
           same_or_newer_mtime(info, source);
}

bool is_root_path(const std::string& path) {
    return !path.empty() && pal::path_parent(path) == path;
}

void populate_stats(const SharedState& shared, double elapsed, CopyStats& stats) {
    stats.files_copied = shared.files_copied.load(std::memory_order_relaxed);
    stats.files_failed = shared.files_failed.load(std::memory_order_relaxed);
    stats.files_skipped = shared.files_skipped.load(std::memory_order_relaxed);
    stats.dirs_created = shared.dirs_created.load(std::memory_order_relaxed);
    stats.dirs_deleted = shared.dirs_deleted.load(std::memory_order_relaxed);
    stats.symlinks_copied = shared.symlinks_copied.load(std::memory_order_relaxed);
    stats.symlinks_skipped = shared.symlinks_skipped.load(std::memory_order_relaxed);
    stats.files_deleted = shared.files_deleted.load(std::memory_order_relaxed);
    stats.files_verified = shared.files_verified.load(std::memory_order_relaxed);
    stats.bytes_copied = shared.bytes_copied.load(std::memory_order_relaxed);
    stats.bytes_skipped = shared.bytes_skipped.load(std::memory_order_relaxed);
    stats.elapsed_seconds = elapsed;
    {
        std::lock_guard<std::mutex> lock(shared.error_mutex);
        stats.errors = shared.errors;
    }
}

}  // namespace

CopyCoordinator::CopyCoordinator(CopyOptions options)
    : options_(std::move(options)), control_(new Control()) {}

CopyCoordinator::~CopyCoordinator() = default;

void CopyCoordinator::set_progress_callback(ProgressCallback callback) {
    std::lock_guard<std::mutex> lock(control_->callback_mutex);
    control_->callback = std::move(callback);
}

void CopyCoordinator::pause() {
    std::lock_guard<std::mutex> lock(control_->pause_mutex);
    control_->paused = true;
    if (control_->state.load() == CopyState::Running) {
        control_->state.store(CopyState::Paused);
    }
}

void CopyCoordinator::resume() {
    {
        std::lock_guard<std::mutex> lock(control_->pause_mutex);
        control_->paused = false;
        if (control_->state.load() == CopyState::Paused) {
            control_->state.store(CopyState::Running);
        }
    }
    control_->pause_cv.notify_all();
}

void CopyCoordinator::cancel() {
    const CopyState current = control_->state.load();
    if (current == CopyState::Completed || current == CopyState::Failed ||
        current == CopyState::Cancelled) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(control_->pause_mutex);
        control_->cancel.store(true);
        control_->state.store(CopyState::Cancelling);
    }
    control_->pause_cv.notify_all();
}

bool CopyCoordinator::cancelled() const { return control_->is_cancelled(); }

CopyState CopyCoordinator::state() const { return control_->state.load(); }

ProgressSnapshot CopyCoordinator::progress() const {
    ProgressSnapshot snapshot;
    snapshot.state = control_->state.load();
    snapshot.bytes_copied = control_->bytes.load(std::memory_order_relaxed);
    snapshot.total_bytes = control_->total_bytes.load(std::memory_order_relaxed);
    snapshot.bytes_skipped = control_->bytes_skipped.load(std::memory_order_relaxed);
    snapshot.files_copied = control_->files_copied.load(std::memory_order_relaxed);
    snapshot.files_total = control_->files_total.load(std::memory_order_relaxed);
    snapshot.files_skipped = control_->files_skipped.load(std::memory_order_relaxed);
    snapshot.files_failed = control_->files_failed.load(std::memory_order_relaxed);
    snapshot.files_deleted = control_->files_deleted.load(std::memory_order_relaxed);
    snapshot.files_verified = control_->files_verified.load(std::memory_order_relaxed);
    snapshot.active_workers = control_->active_workers.load(std::memory_order_relaxed);
    std::chrono::steady_clock::time_point started{};
    std::chrono::steady_clock::time_point finished{};
    {
        std::lock_guard<std::mutex> lock(control_->current_mutex);
        snapshot.current_file = control_->current_file;
        started = control_->started;
        finished = control_->finished;
    }
    snapshot.current_file_bytes =
        control_->current_file_bytes.load(std::memory_order_relaxed);
    snapshot.current_file_size =
        control_->current_file_size.load(std::memory_order_relaxed);
    if (snapshot.state != CopyState::Idle &&
        started != std::chrono::steady_clock::time_point{}) {
        const auto end = finished != std::chrono::steady_clock::time_point{}
                             ? finished
                             : std::chrono::steady_clock::now();
        snapshot.elapsed_seconds = std::chrono::duration<double>(end - started).count();
    }
    double speed = control_->speed.load(std::memory_order_relaxed);
    if (speed <= 0.0 && snapshot.elapsed_seconds > 0.0) {
        speed = static_cast<double>(snapshot.bytes_copied) / snapshot.elapsed_seconds;
    }
    snapshot.bytes_per_second = speed;
    return snapshot;
}

bool CopyCoordinator::copy_tree(const std::string& source,
                                const std::string& destination,
                                CopyStats& stats) {
    stats = CopyStats{};

    control_->cancel.store(false);
    control_->bytes.store(0);
    control_->total_bytes.store(0);
    control_->bytes_skipped.store(0);
    control_->files_copied.store(0);
    control_->files_total.store(0);
    control_->files_skipped.store(0);
    control_->files_failed.store(0);
    control_->files_deleted.store(0);
    control_->files_verified.store(0);
    control_->active_workers.store(0);
    control_->current_file_bytes.store(0);
    control_->current_file_size.store(0);
    control_->speed.store(0.0);
    {
        std::lock_guard<std::mutex> lock(control_->current_mutex);
        control_->started = std::chrono::steady_clock::now();
        control_->finished = std::chrono::steady_clock::time_point{};
        control_->current_file.clear();
    }
    {
        std::lock_guard<std::mutex> lock(control_->pause_mutex);
        if (control_->state.load() == CopyState::Cancelling) {
            // A cancel() issued before the copy started must not be lost by
            // the reset below.
            control_->cancel.store(true);
            control_->state.store(CopyState::Cancelled);
            stats.cancelled = true;
            return false;
        }
        control_->state.store(control_->paused ? CopyState::Paused : CopyState::Running);
    }

    // Any exception between here and the final state assignment must not leave
    // the coordinator reporting Running/Paused forever.
    struct FailureGuard {
        Control* control;
        int uncaught = std::uncaught_exceptions();
        ~FailureGuard() {
            if (std::uncaught_exceptions() <= uncaught) {
                return;
            }
            try {
                std::lock_guard<std::mutex> lock(control->pause_mutex);
                control->cancel.store(true);
                control->state.store(CopyState::Failed);
            } catch (...) {
            }
            control->pause_cv.notify_all();
        }
    } failure_guard{control_.get()};
    (void)failure_guard;

    const auto started = control_->started;
    const bool dry_run = options_.dry_run;
    const bool sync_mode = options_.sync || options_.mirror;
    const PathFilter filter(options_.includes, options_.excludes);

    auto emit_event = [this](CopyEventType type, const std::string& path,
                             const std::string& message) {
        if (!options_.event_callback) {
            return;
        }
        try {
            options_.event_callback(CopyEvent{type, path, message});
        } catch (...) {
            // A logging callback must never break the transfer.
        }
    };
    const std::string src_root = pal::absolute_path(source);
    const std::string dst_root = pal::absolute_path(destination);

    auto fail_early = [this, &stats](const std::string& message) {
        stats.errors.push_back(message);
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(control_->current_mutex);
            control_->finished = now;
            stats.elapsed_seconds =
                std::chrono::duration<double>(now - control_->started).count();
        }
        {
            std::lock_guard<std::mutex> lock(control_->pause_mutex);
            control_->state.store(CopyState::Failed);
        }
        return false;
    };

    if (src_root.empty() || dst_root.empty()) {
        return fail_early("invalid source or destination path");
    }

    if (!pal::is_directory(src_root)) {
        return fail_early("source is not a directory: " + src_root);
    }
    if (src_root == dst_root || is_within(dst_root, src_root)) {
        return fail_early("destination must not be the source or inside it: " + dst_root);
    }
    if (options_.mirror && is_root_path(dst_root)) {
        return fail_early("refusing to mirror a filesystem root: " + dst_root);
    }
    if (options_.mirror && is_within(src_root, dst_root)) {
        return fail_early("refusing to mirror into a destination that contains the source: " +
                          dst_root);
    }
    if (options_.mirror && pal::path_exists(dst_root)) {
        DirEntry destination_info;
        Error destination_err;
        if (pal::get_file_info(dst_root, destination_info, destination_err) &&
            destination_info.type == FileType::Symlink) {
            return fail_early("refusing to mirror into a symlink: " + dst_root);
        }
    }

    std::string canonical_source;
    Error source_canonical_err;
    const bool source_canonical_ok =
        pal::canonical_path(src_root, canonical_source, source_canonical_err);
    const std::string source_key = source_canonical_ok ? canonical_source : src_root;

    if (pal::path_exists(dst_root)) {
        std::string canonical_dst;
        Error dst_canonical_err;
        if (source_canonical_ok &&
            pal::canonical_path(dst_root, canonical_dst, dst_canonical_err) &&
            (canonical_dst == canonical_source ||
             is_within(canonical_dst, canonical_source))) {
            return fail_early("destination resolves inside the source: " + dst_root);
        }
    }

    // Resolve the nearest existing ancestor of a not-yet-created destination.
    // This catches a parent directory that is a symlink into the source, which
    // a purely lexical check would miss and which would otherwise make the
    // copy recurse into (or overwrite) its own input.
    std::string existing_ancestor = dst_root;
    while (!existing_ancestor.empty() && !pal::path_exists(existing_ancestor)) {
        const std::string parent = pal::path_parent(existing_ancestor);
        if (parent.empty() || parent == existing_ancestor) {
            existing_ancestor.clear();
            break;
        }
        existing_ancestor = parent;
    }
    if (!existing_ancestor.empty()) {
        std::string canonical_ancestor;
        Error ancestor_err;
        if (pal::canonical_path(existing_ancestor, canonical_ancestor, ancestor_err)) {
            std::string candidate = canonical_ancestor;
            if (dst_root.size() > existing_ancestor.size()) {
                std::string suffix = dst_root.substr(existing_ancestor.size());
                if (!suffix.empty() && (suffix[0] == '/' || suffix[0] == '\\')) {
                    suffix.erase(0, 1);
                }
                candidate = pal::path_join(canonical_ancestor, suffix);
            }
            candidate = pal::normalize_path(candidate);
            if (candidate == source_key || is_within(candidate, source_key)) {
                return fail_early("destination resolves inside the source: " + dst_root);
            }
        }
    }

    Error err;
    if (dry_run) {
        if (pal::path_exists(dst_root) && !pal::is_directory(dst_root)) {
            return fail_early("destination is not a directory: " + dst_root);
        }
    } else if (!pal::create_directories(dst_root, err)) {
        return fail_early(err.message.empty() ? dst_root : err.message);
    }

    const std::size_t thread_count =
        options_.threads == 0 ? default_thread_count()
                              : static_cast<std::size_t>(options_.threads);
    const std::size_t buffer_count =
        options_.buffer_count == 0 ? std::max<std::size_t>(4, thread_count)
                                   : options_.buffer_count;

    SharedState shared;
    std::vector<DirectoryTimestamp> directory_times;
    std::unordered_set<std::string> source_entries;
    std::vector<std::string> source_directories;
    std::vector<std::string> source_cleanup_links;
    AlignedBufferPool pool(options_.buffer_size, buffer_count);
    ThreadPool workers(thread_count);

    if (options_.move && !dry_run) {
        source_directories.push_back(src_root);
    }

    DirEntry root_info;
    Error root_err;
    if (!dry_run && pal::get_file_info(src_root, root_info, root_err)) {
        if (options_.preserve_timestamps) {
            DirectoryTimestamp record;
            record.path = dst_root;
            record.times = FileTimes::from_entry(root_info);
            directory_times.push_back(std::move(record));
        }
    }

    ProgressCallback callback;
    {
        std::lock_guard<std::mutex> lock(control_->callback_mutex);
        callback = control_->callback;
    }
    std::atomic<bool> reporter_stop{false};
    std::thread reporter;
    if (callback) {
        reporter = std::thread([this, &reporter_stop, callback] {
            try {
                auto last_time = std::chrono::steady_clock::now();
                std::uint64_t last_bytes = control_->bytes.load();
                while (!reporter_stop.load()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    if (reporter_stop.load()) {
                        break;
                    }
                    const auto now = std::chrono::steady_clock::now();
                    const std::uint64_t current = control_->bytes.load();
                    const double delta =
                        std::chrono::duration<double>(now - last_time).count();
                    if (delta > 0.0) {
                        const std::uint64_t advanced =
                            current >= last_bytes ? current - last_bytes : 0;
                        control_->speed.store(
                            static_cast<double>(advanced) / delta);
                    }
                    last_time = now;
                    last_bytes = current;
                    callback(progress());
                }
            } catch (...) {
                // A progress callback must never take down the process.
            }
        });
    }

    struct ReporterGuard {
        std::atomic<bool>& stop;
        std::thread& thread;
        ~ReporterGuard() {
            stop.store(true);
            if (thread.joinable()) {
                try {
                    thread.join();
                } catch (...) {
                }
            }
        }
    } reporter_guard{reporter_stop, reporter};
    (void)reporter_guard;

    // If an exception unwinds after workers were started, wake any worker
    // blocked in the pause gate before the ThreadPool destructor joins them.
    struct UnwindGuard {
        Control* control;
        bool active = true;
        ~UnwindGuard() {
            if (active) {
                {
                    std::lock_guard<std::mutex> lock(control->pause_mutex);
                    control->cancel.store(true);
                    control->state.store(CopyState::Failed);
                }
                control->pause_cv.notify_all();
            }
        }
    } unwind_guard{control_.get()};
    (void)unwind_guard;

    auto enqueue_regular = [this, &pool, &shared, &workers, &emit_event](
                               const std::string& src_path,
                               const std::string& dst_path,
                               const DirEntry& info) {
        const bool queued =
            workers.submit([this, &pool, &shared, &emit_event, src_path, dst_path, info] {
            control_->active_workers.fetch_add(1, std::memory_order_relaxed);
            struct TaskGuard {
                Control* control;
                const std::string& path;
                ~TaskGuard() {
                    control->active_workers.fetch_sub(1, std::memory_order_relaxed);
                    std::lock_guard<std::mutex> lock(control->current_mutex);
                    if (control->current_file == path) {
                        control->current_file.clear();
                        control->current_file_bytes.store(0, std::memory_order_relaxed);
                        control->current_file_size.store(0, std::memory_order_relaxed);
                    }
                }
            } task_guard{control_.get(), dst_path};
            (void)task_guard;

            std::atomic<std::uint64_t> task_bytes{0};
            try {
                {
                    std::lock_guard<std::mutex> lock(control_->current_mutex);
                    control_->current_file = dst_path;
                    control_->current_file_bytes.store(0, std::memory_order_relaxed);
                    control_->current_file_size.store(info.size,
                                                      std::memory_order_relaxed);
                }

                pal::CopyControl copy_control;
                copy_control.should_cancel = [this] { return control_->cancel.load(); };
                copy_control.pause_gate = [this] { return control_->pause_gate(); };
                copy_control.on_bytes = [this, &task_bytes](std::uint64_t count) {
                    task_bytes.fetch_add(count, std::memory_order_relaxed);
                    control_->bytes.fetch_add(count, std::memory_order_relaxed);
                    control_->current_file_bytes.fetch_add(count,
                                                           std::memory_order_relaxed);
                };

                bool success = false;
                Error task_error;
                pal::FileCopyOutcome outcome;

                AlignedBufferPool::Block block = pool.acquire();
                if (!block) {
                    task_error.code = ErrorCode::IoError;
                    task_error.message = "buffer pool exhausted for " + src_path;
                } else {
                    pal::FileCopyRequest request;
                    request.source = src_path;
                    request.destination = dst_path;
                    request.expected_size = info.size;
                    request.preserve_timestamps = options_.preserve_timestamps;
                    request.times = FileTimes::from_entry(info);
                    request.buffer = block.data();
                    request.buffer_size = block.size();
                    request.fast_path_threshold = options_.fast_path_threshold;
                    request.allow_fast_path = options_.enable_fast_path;
                    request.control = &copy_control;

                    RetryPolicy policy;
                    policy.retries = options_.retries;
                    policy.wait_ms = options_.retry_wait_ms;

                    success = run_with_retries(
                        policy,
                        [this, &request, &outcome, &task_bytes](Error& attempt_error) {
                            const std::uint64_t before =
                                task_bytes.load(std::memory_order_relaxed);
                            if (!pal::copy_file(request, outcome, attempt_error)) {
                                const std::uint64_t after =
                                    task_bytes.load(std::memory_order_relaxed);
                                const std::uint64_t delta = after - before;
                                if (delta > 0) {
                                    task_bytes.fetch_sub(delta, std::memory_order_relaxed);
                                    control_->bytes.fetch_sub(delta,
                                                              std::memory_order_relaxed);
                                    const std::uint64_t current =
                                        control_->current_file_bytes.load(
                                            std::memory_order_relaxed);
                                    if (delta <= current) {
                                        control_->current_file_bytes.fetch_sub(
                                            delta, std::memory_order_relaxed);
                                    } else {
                                        control_->current_file_bytes.store(
                                            0, std::memory_order_relaxed);
                                    }
                                }
                                return false;
                            }
                            if (options_.verify && !verify_files(request.source,
                                                                 request.destination,
                                                                 attempt_error)) {
                                const std::uint64_t after =
                                    task_bytes.load(std::memory_order_relaxed);
                                const std::uint64_t delta = after - before;
                                if (delta > 0) {
                                    task_bytes.fetch_sub(delta, std::memory_order_relaxed);
                                    control_->bytes.fetch_sub(delta,
                                                              std::memory_order_relaxed);
                                    const std::uint64_t current =
                                        control_->current_file_bytes.load(
                                            std::memory_order_relaxed);
                                    if (delta <= current) {
                                        control_->current_file_bytes.fetch_sub(
                                            delta, std::memory_order_relaxed);
                                    } else {
                                        control_->current_file_bytes.store(
                                            0, std::memory_order_relaxed);
                                    }
                                }
                                Error cleanup_err;
                                pal::remove_file(request.destination, cleanup_err);
                                return false;
                            }
                            return true;
                        },
                        [this] { return control_->cancel.load(); },
                        [this] { return control_->pause_gate(); }, task_error,
                        [&emit_event, &src_path](unsigned attempt, const Error& retry_error) {
                            emit_event(CopyEventType::Retry, src_path,
                                       "attempt " + std::to_string(attempt) +
                                           " failed: " + retry_error.message);
                        });
                }

                if (success) {
                    const std::uint64_t reported =
                        task_bytes.load(std::memory_order_relaxed);
                    if (reported != outcome.bytes_copied) {
                        if (reported > outcome.bytes_copied) {
                            const std::uint64_t delta = reported - outcome.bytes_copied;
                            control_->bytes.fetch_sub(delta, std::memory_order_relaxed);
                            const std::uint64_t current =
                                control_->current_file_bytes.load(
                                    std::memory_order_relaxed);
                            if (delta <= current) {
                                control_->current_file_bytes.fetch_sub(
                                    delta, std::memory_order_relaxed);
                            } else {
                                control_->current_file_bytes.store(
                                    0, std::memory_order_relaxed);
                            }
                        } else {
                            const std::uint64_t delta = outcome.bytes_copied - reported;
                            control_->bytes.fetch_add(delta, std::memory_order_relaxed);
                            control_->current_file_bytes.fetch_add(
                                delta, std::memory_order_relaxed);
                        }
                    }
                    if (options_.verify) {
                        shared.files_verified.fetch_add(1, std::memory_order_relaxed);
                        control_->files_verified.fetch_add(1, std::memory_order_relaxed);
                        emit_event(CopyEventType::Verified, dst_path, "");
                    }
                    if (options_.move) {
                        Error remove_err;
                        if (!pal::remove_file(src_path, remove_err)) {
                            success = false;
                            task_error = remove_err;
                        } else {
                            shared.files_deleted.fetch_add(1, std::memory_order_relaxed);
                            control_->files_deleted.fetch_add(1,
                                                              std::memory_order_relaxed);
                            emit_event(CopyEventType::Moved, src_path, "");
                        }
                    }
                    if (success) {
                        shared.files_copied.fetch_add(1, std::memory_order_relaxed);
                        shared.bytes_copied.fetch_add(outcome.bytes_copied,
                                                      std::memory_order_relaxed);
                        control_->files_copied.fetch_add(1, std::memory_order_relaxed);
                        emit_event(CopyEventType::Copied, dst_path, "");
                    } else {
                        shared.files_failed.fetch_add(1, std::memory_order_relaxed);
                        control_->files_failed.fetch_add(1, std::memory_order_relaxed);
                        shared.record_error(task_error.message.empty() ? src_path
                                                                       : task_error.message);
                        emit_event(CopyEventType::Failed, src_path,
                                   task_error.message.empty() ? src_path
                                                              : task_error.message);
                    }
                } else if (task_error.code != ErrorCode::Cancelled) {
                    shared.files_failed.fetch_add(1, std::memory_order_relaxed);
                    control_->files_failed.fetch_add(1, std::memory_order_relaxed);
                    shared.record_error(task_error.message.empty() ? src_path
                                                                   : task_error.message);
                    emit_event(CopyEventType::Failed, src_path,
                               task_error.message.empty() ? src_path
                                                          : task_error.message);
                }
            } catch (const std::exception& error) {
                const std::uint64_t reported = task_bytes.load(std::memory_order_relaxed);
                if (reported > 0) {
                    task_bytes.fetch_sub(reported, std::memory_order_relaxed);
                    control_->bytes.fetch_sub(reported, std::memory_order_relaxed);
                }
                shared.files_failed.fetch_add(1, std::memory_order_relaxed);
                control_->files_failed.fetch_add(1, std::memory_order_relaxed);
                const std::string message =
                    std::string("copy task failed for ") + src_path + ": " + error.what();
                shared.record_error(message);
                emit_event(CopyEventType::Failed, src_path, message);
            } catch (...) {
                const std::uint64_t reported = task_bytes.load(std::memory_order_relaxed);
                if (reported > 0) {
                    task_bytes.fetch_sub(reported, std::memory_order_relaxed);
                    control_->bytes.fetch_sub(reported, std::memory_order_relaxed);
                }
                shared.files_failed.fetch_add(1, std::memory_order_relaxed);
                control_->files_failed.fetch_add(1, std::memory_order_relaxed);
                const std::string message = "copy task failed for " + src_path;
                shared.record_error(message);
                emit_event(CopyEventType::Failed, src_path, message);
            }
        });
        if (!queued) {
            shared.files_failed.fetch_add(1, std::memory_order_relaxed);
            control_->files_failed.fetch_add(1, std::memory_order_relaxed);
            const std::string message = "failed to enqueue copy task for " + src_path;
            shared.record_error(message);
            emit_event(CopyEventType::Failed, src_path, message);
        }
    };

    auto process_regular = [this, &filter, &shared, &enqueue_regular, &emit_event,
                            dry_run, sync_mode](const std::string& src_path,
                                       const std::string& dst_path,
                                       const std::string& relative,
                                       const DirEntry& info) {
        control_->files_total.fetch_add(1, std::memory_order_relaxed);
        control_->total_bytes.fetch_add(info.size, std::memory_order_relaxed);

        if (!filter.selected(relative)) {
            shared.files_skipped.fetch_add(1, std::memory_order_relaxed);
            control_->files_skipped.fetch_add(1, std::memory_order_relaxed);
            shared.bytes_skipped.fetch_add(info.size, std::memory_order_relaxed);
            control_->bytes_skipped.fetch_add(info.size, std::memory_order_relaxed);
            emit_event(CopyEventType::Skipped, relative, "excluded by filter");
            return;
        }
        if (!options_.overwrite && pal::path_exists(dst_path)) {
            shared.files_skipped.fetch_add(1, std::memory_order_relaxed);
            control_->files_skipped.fetch_add(1, std::memory_order_relaxed);
            shared.bytes_skipped.fetch_add(info.size, std::memory_order_relaxed);
            control_->bytes_skipped.fetch_add(info.size, std::memory_order_relaxed);
            emit_event(CopyEventType::Skipped, relative, "destination exists");
            return;
        }
        if (sync_mode && sync_skip_candidate(dst_path, info)) {
            shared.files_skipped.fetch_add(1, std::memory_order_relaxed);
            control_->files_skipped.fetch_add(1, std::memory_order_relaxed);
            shared.bytes_skipped.fetch_add(info.size, std::memory_order_relaxed);
            control_->bytes_skipped.fetch_add(info.size, std::memory_order_relaxed);
            emit_event(CopyEventType::Skipped, relative, "up to date");
            return;
        }

        if (dry_run) {
            shared.files_copied.fetch_add(1, std::memory_order_relaxed);
            shared.bytes_copied.fetch_add(info.size, std::memory_order_relaxed);
            control_->files_copied.fetch_add(1, std::memory_order_relaxed);
            control_->bytes.fetch_add(info.size, std::memory_order_relaxed);
            if (options_.move) {
                shared.files_deleted.fetch_add(1, std::memory_order_relaxed);
                control_->files_deleted.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
        enqueue_regular(src_path, dst_path, info);
    };

    struct Frame {
        std::string source;
        std::string destination;
        std::string relative;
        std::vector<std::string> ancestors;  // canonical keys, Dereference only
    };
    std::vector<Frame> stack;
    std::vector<std::string> root_ancestors;
    if (options_.symlinks == SymlinkPolicy::Dereference) {
        root_ancestors.push_back(canonical_key(src_root));
    }
    stack.push_back(Frame{src_root, dst_root, std::string(), std::move(root_ancestors)});

    auto process_symlink = [&](const std::string& src_child, const std::string& dst_child,
                               const std::string& relative, const DirEntry& entry,
                               const std::vector<std::string>& ancestors,
                               std::vector<Frame>& frames) {
        if (filter.excluded(relative)) {
            return;
        }
        source_entries.insert(relative_key(relative));

        if (options_.symlinks == SymlinkPolicy::Skip) {
            shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
            emit_event(CopyEventType::Skipped, relative, "symlink policy: skip");
            return;
        }
        if (options_.symlinks == SymlinkPolicy::CopyLink) {
            if (!filter.selected(relative)) {
                shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
                emit_event(CopyEventType::Skipped, relative, "excluded by filter");
                return;
            }
            if (!options_.overwrite && pal::path_exists(dst_child)) {
                shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
                emit_event(CopyEventType::Skipped, relative, "destination exists");
                return;
            }
            std::string target;
            Error link_err;
            if (!pal::read_symlink(src_child, target, link_err)) {
                const std::string message =
                    link_err.message.empty() ? src_child : link_err.message;
                shared.record_error(message);
                shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
                shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                emit_event(CopyEventType::Failed, relative, message);
                return;
            }
            bool target_is_directory = false;
            DirEntry followed;
            Error follow_err;
            if (pal::get_file_info_follow(src_child, followed, follow_err)) {
                target_is_directory = followed.type == FileType::Directory;
            }
            if (dry_run) {
                shared.symlinks_copied.fetch_add(1, std::memory_order_relaxed);
                if (options_.move) {
                    shared.files_deleted.fetch_add(1, std::memory_order_relaxed);
                    control_->files_deleted.fetch_add(1, std::memory_order_relaxed);
                }
                return;
            }
            if (options_.overwrite && pal::path_exists(dst_child)) {
                Error remove_err;
                if (!pal::remove_file(dst_child, remove_err)) {
                    Error dir_err;
                    pal::remove_directory(dst_child, dir_err);
                }
            }
            if (!pal::create_symlink(target, dst_child, target_is_directory, link_err)) {
                const std::string message =
                    link_err.message.empty() ? src_child : link_err.message;
                shared.record_error(message);
                shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
                shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                emit_event(CopyEventType::Failed, relative, message);
                return;
            }
            shared.symlinks_copied.fetch_add(1, std::memory_order_relaxed);
            emit_event(CopyEventType::Copied, relative, "symlink");
            if (options_.move) {
                Error remove_err;
                if (pal::remove_file(src_child, remove_err)) {
                    shared.files_deleted.fetch_add(1, std::memory_order_relaxed);
                    control_->files_deleted.fetch_add(1, std::memory_order_relaxed);
                    emit_event(CopyEventType::Moved, relative, "symlink");
                } else {
                    const std::string message =
                        remove_err.message.empty() ? src_child : remove_err.message;
                    shared.record_error(message);
                    shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                    emit_event(CopyEventType::Failed, relative, message);
                }
            }
            return;
        }

        // Dereference: copy the target's contents.
        DirEntry followed;
        Error follow_err;
        if (!pal::get_file_info_follow(src_child, followed, follow_err)) {
            shared.record_error(follow_err.message.empty() ? src_child : follow_err.message);
            shared.other_errors.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (followed.type == FileType::Directory) {
            const std::string key = canonical_key(src_child);
            if (std::find(ancestors.begin(), ancestors.end(), key) != ancestors.end()) {
                shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            if (dry_run) {
                shared.dirs_created.fetch_add(1, std::memory_order_relaxed);
            } else {
                Error mkdir_err;
                if (!pal::create_directory(dst_child, mkdir_err)) {
                    shared.record_error(mkdir_err.message.empty() ? dst_child
                                                                 : mkdir_err.message);
                    shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                shared.dirs_created.fetch_add(1, std::memory_order_relaxed);
                if (options_.preserve_timestamps) {
                    DirectoryTimestamp record;
                    record.path = dst_child;
                    record.times = FileTimes::from_entry(followed);
                    directory_times.push_back(std::move(record));
                }
                if (options_.move) {
                    source_cleanup_links.push_back(src_child);
                }
            }
            std::vector<std::string> child_ancestors = ancestors;
            child_ancestors.push_back(key);
            frames.push_back(Frame{src_child, dst_child, relative,
                                   std::move(child_ancestors)});
        } else if (followed.type == FileType::Regular) {
            DirEntry copy_info = followed;
            copy_info.name = entry.name;
            process_regular(src_child, dst_child, relative, copy_info);
        } else {
            shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
        }
    };

    while (!stack.empty()) {
        if (!control_->pause_gate()) {
            break;
        }
        if (control_->cancel.load()) {
            break;
        }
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
            if (control_->cancel.load()) {
                break;
            }
            const std::string src_child = pal::path_join(frame.source, entry.name);
            const std::string dst_child = pal::path_join(frame.destination, entry.name);
            const std::string relative =
                frame.relative.empty() ? entry.name : frame.relative + "/" + entry.name;

            if (entry.type == FileType::Directory) {
                if (filter.excluded(relative)) {
                    continue;
                }
                source_entries.insert(relative_key(relative));
                std::vector<std::string> child_ancestors = frame.ancestors;
                if (options_.symlinks == SymlinkPolicy::Dereference) {
                    const std::string key = canonical_key(src_child);
                    if (std::find(frame.ancestors.begin(), frame.ancestors.end(), key) !=
                        frame.ancestors.end()) {
                        shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    child_ancestors.push_back(key);
                }
                if (dry_run) {
                    shared.dirs_created.fetch_add(1, std::memory_order_relaxed);
                } else {
                    Error mkdir_err;
                    if (!pal::create_directory(dst_child, mkdir_err)) {
                        shared.record_error(mkdir_err.message.empty() ? dst_child
                                                                     : mkdir_err.message);
                        shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    shared.dirs_created.fetch_add(1, std::memory_order_relaxed);
                    if (options_.move) {
                        source_directories.push_back(src_child);
                    }
                    if (options_.preserve_timestamps) {
                        DirectoryTimestamp record;
                        record.path = dst_child;
                        record.times = FileTimes::from_entry(entry);
                        directory_times.push_back(std::move(record));
                    }
                }
                stack.push_back(Frame{src_child, dst_child, relative,
                                      std::move(child_ancestors)});
            } else if (entry.type == FileType::Regular) {
                if (!filter.excluded(relative)) {
                    source_entries.insert(relative_key(relative));
                }
                process_regular(src_child, dst_child, relative, entry);
            } else if (entry.type == FileType::Symlink) {
                process_symlink(src_child, dst_child, relative, entry, frame.ancestors,
                                stack);
            } else {
                if (!filter.excluded(relative)) {
                    source_entries.insert(relative_key(relative));
                }
                shared.symlinks_skipped.fetch_add(1, std::memory_order_relaxed);
                emit_event(CopyEventType::Skipped, relative, "unsupported file type");
            }
        }
        if (read_err) {
            shared.record_error(read_err.message.empty() ? frame.source : read_err.message);
            shared.other_errors.fetch_add(1, std::memory_order_relaxed);
        }
    }

    workers.wait_idle();

    if (options_.mirror) {
        struct DestinationEntry {
            std::string path;
            std::string relative;
            FileType type = FileType::Other;
            bool protected_path = false;
            bool has_protected = false;
            bool has_source = false;
        };
        std::vector<DestinationEntry> destination_entries;
        std::function<std::pair<bool, bool>(const std::string&, const std::string&)> walk =
            [&](const std::string& path, const std::string& relative) -> std::pair<bool, bool> {
            Error open_err;
            std::unique_ptr<pal::DirReader> reader = pal::DirReader::open(path, open_err);
            if (!reader) {
                shared.record_error(open_err.message.empty() ? path : open_err.message);
                shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                return {false, false};
            }
            bool has_protected = false;
            bool has_source = false;
            DirEntry entry;
            Error read_err;
            while (reader->next(entry, read_err)) {
                const std::string child_path = pal::path_join(path, entry.name);
                const std::string child_relative =
                    relative.empty() ? entry.name : relative + "/" + entry.name;
                const bool protected_path =
                    filter.protected_from_mirror(child_relative);
                const bool source_path =
                    source_entries.find(relative_key(child_relative)) !=
                    source_entries.end();

                if (entry.type == FileType::Directory) {
                    const auto child_flags = walk(child_path, child_relative);
                    DestinationEntry child;
                    child.path = child_path;
                    child.relative = child_relative;
                    child.type = entry.type;
                    child.protected_path = protected_path;
                    child.has_protected = protected_path || child_flags.first;
                    child.has_source = source_path || child_flags.second;
                    has_protected = has_protected || child.has_protected;
                    has_source = has_source || child.has_source;
                    destination_entries.push_back(std::move(child));
                } else {
                    DestinationEntry child;
                    child.path = child_path;
                    child.relative = child_relative;
                    child.type = entry.type;
                    child.protected_path = protected_path;
                    child.has_protected = protected_path;
                    child.has_source = source_path;
                    has_protected = has_protected || child.has_protected;
                    has_source = has_source || child.has_source;
                    destination_entries.push_back(std::move(child));
                }
            }
            if (read_err) {
                shared.record_error(read_err.message.empty() ? path : read_err.message);
                shared.other_errors.fetch_add(1, std::memory_order_relaxed);
            }
            return {has_protected, has_source};
        };

        if (pal::path_exists(dst_root)) {
            walk(dst_root, std::string());
        }

        for (const DestinationEntry& entry : destination_entries) {
            if (entry.protected_path || entry.has_source) {
                continue;
            }
            if (entry.type == FileType::Directory) {
                if (entry.has_protected) {
                    continue;
                }
                if (dry_run) {
                    shared.dirs_deleted.fetch_add(1, std::memory_order_relaxed);
                    emit_event(CopyEventType::Deleted, entry.relative, "planned directory");
                    continue;
                }
                Error remove_err;
                if (pal::remove_directory(entry.path, remove_err)) {
                    shared.dirs_deleted.fetch_add(1, std::memory_order_relaxed);
                    emit_event(CopyEventType::Deleted, entry.relative, "directory");
                } else {
                    const std::string message =
                        remove_err.message.empty() ? entry.path : remove_err.message;
                    shared.record_error(message);
                    shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                    emit_event(CopyEventType::Failed, entry.relative, message);
                }
            } else {
                if (dry_run) {
                    shared.files_deleted.fetch_add(1, std::memory_order_relaxed);
                    control_->files_deleted.fetch_add(1, std::memory_order_relaxed);
                    emit_event(CopyEventType::Deleted, entry.relative, "planned file");
                    continue;
                }
                Error remove_err;
                if (pal::remove_file(entry.path, remove_err)) {
                    shared.files_deleted.fetch_add(1, std::memory_order_relaxed);
                    control_->files_deleted.fetch_add(1, std::memory_order_relaxed);
                    emit_event(CopyEventType::Deleted, entry.relative, "file");
                } else {
                    const std::string message =
                        remove_err.message.empty() ? entry.path : remove_err.message;
                    shared.record_error(message);
                    shared.other_errors.fetch_add(1, std::memory_order_relaxed);
                    emit_event(CopyEventType::Failed, entry.relative, message);
                }
            }
        }
    }

    if (options_.move && !dry_run) {
        if (shared.files_failed.load(std::memory_order_relaxed) == 0 &&
            shared.other_errors.load(std::memory_order_relaxed) == 0) {
            for (const std::string& link : source_cleanup_links) {
                Error remove_err;
                if (pal::remove_file(link, remove_err)) {
                    shared.files_deleted.fetch_add(1, std::memory_order_relaxed);
                    control_->files_deleted.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
        // Delete empty source directories deepest-first. Non-empty directories
        // (for example ones containing excluded or skipped files) are left in
        // place, so a move never removes data it did not copy.
        std::sort(source_directories.begin(), source_directories.end(),
                  [](const std::string& left, const std::string& right) {
                      return left.size() > right.size();
                  });
        for (const std::string& directory : source_directories) {
            Error remove_err;
            if (pal::remove_directory(directory, remove_err)) {
                shared.dirs_deleted.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    if (options_.preserve_timestamps && !dry_run) {
        for (auto it = directory_times.rbegin(); it != directory_times.rend(); ++it) {
            Error time_err;
            if (!pal::set_file_times(it->path, it->times, time_err)) {
                shared.record_error(time_err.message.empty() ? it->path : time_err.message);
                shared.other_errors.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    reporter_stop.store(true);
    if (reporter.joinable()) {
        reporter.join();
    }

    const bool was_cancelled = control_->cancel.load();
    const bool clean = shared.files_failed.load() == 0 &&
                       shared.other_errors.load() == 0;
    const CopyState final_state = was_cancelled
                                      ? CopyState::Cancelled
                                      : (clean ? CopyState::Completed : CopyState::Failed);

    const auto finished = std::chrono::steady_clock::now();
    const double elapsed = std::chrono::duration<double>(finished - started).count();
    {
        std::lock_guard<std::mutex> lock(control_->current_mutex);
        control_->finished = finished;
    }
    {
        std::lock_guard<std::mutex> lock(control_->pause_mutex);
        control_->state.store(final_state);
    }
    populate_stats(shared, elapsed, stats);
    stats.cancelled = was_cancelled;
    stats.files_total = control_->files_total.load(std::memory_order_relaxed);
    stats.bytes_total = control_->total_bytes.load(std::memory_order_relaxed);

    if (callback) {
        try {
            callback(progress());
        } catch (...) {
        }
    }

    unwind_guard.active = false;
    return final_state == CopyState::Completed;
}

}  // namespace dynacopy
