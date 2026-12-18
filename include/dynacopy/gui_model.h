// DynaCopy - GUI state and transfer orchestration.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// This header deliberately has no SDL2 or Dear ImGui dependency. The GUI
// front end renders these models; tests can drive them headlessly.

#ifndef DYNACOPY_GUI_MODEL_H
#define DYNACOPY_GUI_MODEL_H

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "dynacopy/config.h"
#include "dynacopy/coordinator.h"

namespace dynacopy {

enum class TransferMode {
    Copy,
    Sync,
    Mirror,
    Move
};

inline const char* to_string(TransferMode mode) {
    switch (mode) {
        case TransferMode::Copy:   return "Standard copy";
        case TransferMode::Sync:   return "Sync";
        case TransferMode::Mirror: return "Mirror";
        case TransferMode::Move:   return "Move";
    }
    return "Unknown";
}

enum class LogLevel {
    Info,
    Success,
    Warning,
    Error
};

struct LogEntry {
    LogLevel level = LogLevel::Info;
    double timestamp = 0.0;
    std::string message;
};

struct SpeedSample {
    double timestamp = 0.0;       ///< Seconds from an arbitrary epoch.
    double mib_per_second = 0.0;  ///< Throughput in MiB/s.
};

/// Editable GUI settings. The controller converts these to CopyOptions.
struct GuiSettings {
    /// Single-source compatibility field. When non-empty it is used as the
    /// first source unless sources already contains it.
    std::string source;
    std::string destination;
    TransferMode mode = TransferMode::Copy;
    bool verify = false;
    bool preserve_times = true;
    bool no_overwrite = false;
    bool dry_run = false;
    unsigned threads = 0;  ///< 0 = hardware concurrency.
    unsigned retries = 3;
    unsigned retry_wait_ms = 500;
    SymlinkPolicy symlinks = default_symlink_policy();
    std::string excludes;  ///< Newline/comma/semicolon separated globs.
    std::string includes;
    /// Opt-in clipboard interceptor preference (installed by dynacopy-integrate).
    bool intercept_paste = false;
    /// Multi-selection source list; file-manager batch launches populate this.
    std::vector<std::string> sources;

    // --- M7 ---------------------------------------------------------------

    HardwareProfile profile = HardwareProfile::BalancedSSD;
    /// Ask shows the File Exists dialog; CLI-style values run unattended.
    CollisionPolicy collision = CollisionPolicy::Overwrite;
    /// KiB/s; 0 = unlimited.
    std::uint64_t speed_limit_kbps = 0;
    bool skip_space_check = false;
    /// Default OS integration + paste agent toggle (dashboard).
    bool integration_enabled = false;
    /// 0 = detect the destination volume; non-zero overrides it.
    std::uint64_t available_bytes_override = 0;
};

/// Copies the persisted subset of @p settings into a Config.
Config gui_settings_to_config(const GuiSettings& settings);

/// Applies persisted defaults onto @p settings, leaving launch-provided
/// sources/destination/mode untouched.
void apply_config_to_gui_settings(const Config& config, GuiSettings& settings);

/// One row of the editable transfer queue.
struct QueuedItem {
    std::string source;
    bool skipped = false;  ///< Removed/skipped by the user before it started.
    bool started = false;  ///< Handed to a copy batch.
};

/// Thread-safe transfer queue. The GUI thread mutates it; the copy thread
/// consults it through CopyOptions::source_gate.
class TransferQueue {
public:
    void set_sources(const std::vector<std::string>& sources);
    /// Adds @p source unless empty or already queued. Returns true if added.
    bool add(const std::string& source);
    /// Removes a not-yet-started item. Returns false for started/missing rows.
    bool remove_at(std::size_t index);
    /// Marks a not-yet-started item skipped.
    bool skip_at(std::size_t index);
    void clear();

    std::vector<QueuedItem> items() const;
    std::size_t size() const;
    std::vector<std::string> pending_sources() const;
    std::size_t pending_count() const;
    bool has_pending() const;
    /// True when @p source is queued and not skipped (the copy gate).
    bool copyable(const std::string& source) const;

    void mark_started(const std::vector<std::string>& sources);
    void reset_started();

private:
    mutable std::mutex mutex_;
    std::vector<QueuedItem> items_;
};

/// Parsed command line for `dynacopy-gui`. The parser is headless and covered
/// by tests so shell integrations and GUI launches share one grammar.
struct GuiLaunchOptions {
    std::vector<std::string> sources;
    std::string destination;
    TransferMode mode = TransferMode::Copy;
    bool auto_start = false;
    bool help = false;
    bool version = false;
    std::string error;
};

GuiLaunchOptions parse_launch_args(const std::vector<std::string>& args);
GuiLaunchOptions parse_launch_args(int argc, const char* const* argv);

/// Pure presentation/state model. It owns no rendering code and is safe to
/// unit-test without a display.
class TransferViewModel {
public:
    static constexpr std::size_t kMaxSpeedSamples = 60;
    static constexpr std::size_t kMaxLogEntries = 1000;

    GuiSettings& settings() { return settings_; }
    const GuiSettings& settings() const { return settings_; }

    CopyState state() const { return state_; }
    void set_state(CopyState state) { state_ = state; }

    /// Starts a new transfer: clears progress/speed/log state.
    void begin();
    void pause();
    void resume();
    /// Completes a transfer. Cancellation wins over success.
    void finish(bool success, bool cancelled = false);
    void fail();

    /// Applies a coordinator snapshot. @p now_seconds is a monotonic clock in
    /// seconds; speed samples are recorded at most once per second.
    void apply_progress(const ProgressSnapshot& snapshot, double now_seconds);

    /// Explicitly records a rolling throughput sample. Samples older than 60
    /// seconds are discarded and the history is capped at 60 entries.
    void record_speed_sample(double now_seconds, double mib_per_second);

    void add_log(LogLevel level, std::string message, double now_seconds = 0.0);
    void clear_logs();

    const ProgressSnapshot& progress() const { return progress_; }
    const CopyStats& stats() const { return stats_; }
    void set_stats(const CopyStats& stats) { stats_ = stats; }

    const std::vector<SpeedSample>& speed_history() const { return speed_history_; }
    const std::vector<LogEntry>& logs() const { return logs_; }

    double current_speed_mib() const;
    double eta_seconds() const;
    double progress_fraction() const;
    bool can_start() const;
    bool is_active() const;

    /// Converts the editable settings into libdynacopy copy options.
    CopyOptions to_copy_options() const;

    // Formatting helpers used by the GUI and tests.
    static std::string format_bytes(std::uint64_t bytes);
    static std::string format_duration(double seconds);
    static std::string format_eta(double seconds);
    static std::string format_speed(double mib_per_second);
    static std::string status_text(CopyState state);

private:
    GuiSettings settings_;
    CopyState state_ = CopyState::Idle;
    ProgressSnapshot progress_;
    CopyStats stats_;
    std::vector<SpeedSample> speed_history_;
    std::vector<LogEntry> logs_;
    double last_speed_sample_time_ = -1.0;
    std::uint64_t last_progress_files_skipped_ = 0;
    std::uint64_t last_progress_files_failed_ = 0;
    std::uint64_t last_progress_files_verified_ = 0;
};

/// Owns the active CopyCoordinator and a worker thread. All methods except the
/// worker internals are intended to be called from the GUI thread.
class GuiController {
public:
    /// A collision waiting for the user. Read under the controller's lock and
    /// answer with answer_collision().
    struct CollisionPrompt {
        bool active = false;
        CollisionInfo info;
    };

    /// An insufficient-disk-space warning waiting for the user.
    struct DiskSpacePrompt {
        bool active = false;
        DiskSpaceCheck info;
    };

    GuiController();
    ~GuiController();

    GuiController(const GuiController&) = delete;
    GuiController& operator=(const GuiController&) = delete;

    TransferViewModel& view_model() { return view_; }
    const TransferViewModel& view_model() const { return view_; }

    /// Starts the transfer in a background thread. Returns false when settings
    /// are incomplete, a transfer is already active, or validation fails.
    bool start();
    /// Pumps progress and final stats into the view model. Call once per frame.
    void update();
    void pause();
    void resume();
    void cancel();
    bool running() const;

    // --- M7: live queue ---------------------------------------------------

    TransferQueue& queue() { return queue_; }
    const TransferQueue& queue() const { return queue_; }
    bool enqueue(const std::string& source);
    bool enqueue(const std::vector<std::string>& sources);
    bool remove_queued(std::size_t index);
    bool skip_queued(std::size_t index);
    void clear_queue();

    // --- M7: live speed limit ---------------------------------------------

    void set_speed_limit_kbps(std::uint64_t kbps);
    std::uint64_t speed_limit_kbps() const;

    // --- M7: interactive prompts -----------------------------------------

    CollisionPrompt collision_prompt() const;
    DiskSpacePrompt disk_space_prompt() const;
    void answer_collision(CollisionDecision decision, bool apply_to_all = false);
    void answer_disk_space(bool proceed);

    /// Resolver used by the active transfer (nullptr before the first start).
    std::shared_ptr<CollisionResolver> collision_resolver() const {
        return collision_;
    }

private:
    void join_worker();
    void drain_events();
    CollisionAnswer wait_for_collision_answer(const CollisionInfo& info);
    bool wait_for_disk_space_answer(const DiskSpaceCheck& info);

    TransferViewModel view_;
    std::unique_ptr<CopyCoordinator> coordinator_;
    std::thread worker_;
    mutable std::mutex result_mutex_;
    CopyStats result_stats_;
    bool result_ok_ = false;
    std::atomic<bool> worker_done_{false};
    std::mutex event_mutex_;
    std::vector<CopyEvent> pending_events_;

    TransferQueue queue_;
    std::shared_ptr<CollisionResolver> collision_;

    mutable std::mutex prompt_mutex_;
    std::condition_variable prompt_cv_;
    CollisionPrompt collision_prompt_;
    CollisionAnswer collision_answer_;
    bool collision_answer_ready_ = false;
    DiskSpacePrompt disk_space_prompt_;
    bool disk_space_answer_ = false;
    bool disk_space_answer_ready_ = false;
    std::atomic<bool> prompt_cancel_{false};
    bool batch_mode_ = false;
};

}  // namespace dynacopy

#endif  // DYNACOPY_GUI_MODEL_H
