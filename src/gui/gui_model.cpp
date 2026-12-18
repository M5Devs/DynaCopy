// DynaCopy - GUI state and transfer orchestration implementation.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/gui_model.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace dynacopy {
namespace {

double now_seconds() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::vector<std::string> split_patterns(const std::string& text) {
    std::vector<std::string> patterns;
    std::string current;
    auto flush = [&]() {
        std::size_t begin = 0;
        std::size_t end = current.size();
        while (begin < end && (current[begin] == ' ' || current[begin] == '\t' ||
                               current[begin] == '\r')) {
            ++begin;
        }
        while (end > begin && (current[end - 1] == ' ' || current[end - 1] == '\t' ||
                               current[end - 1] == '\r')) {
            --end;
        }
        if (end > begin) {
            patterns.push_back(current.substr(begin, end - begin));
        }
        current.clear();
    };
    for (char ch : text) {
        if (ch == '\n' || ch == ',' || ch == ';') {
            flush();
        } else {
            current.push_back(ch);
        }
    }
    flush();
    return patterns;
}

std::vector<std::string> effective_sources(const GuiSettings& settings) {
    std::vector<std::string> sources;
    sources.reserve(settings.sources.size() + 1);
    if (!settings.source.empty()) {
        sources.push_back(settings.source);
    }
    for (const std::string& source : settings.sources) {
        if (!source.empty() &&
            std::find(sources.begin(), sources.end(), source) == sources.end()) {
            sources.push_back(source);
        }
    }
    return sources;
}

}  // namespace

GuiLaunchOptions parse_launch_args(const std::vector<std::string>& args) {
    GuiLaunchOptions result;
    bool positional_only = false;
    auto is_option = [](const std::string& value) {
        return value.size() >= 2 && value[0] == '-' && value[1] == '-';
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (positional_only) {
            result.sources.push_back(arg);
            continue;
        }
        if (arg == "--") {
            positional_only = true;
        } else if (arg == "--help" || arg == "-h") {
            result.help = true;
        } else if (arg == "--version" || arg == "-V") {
            result.version = true;
        } else if (arg == "--auto-start") {
            result.auto_start = true;
        } else if (arg == "--mode") {
            if (i + 1 >= args.size()) {
                result.error = "--mode requires copy, move, sync, or mirror";
                break;
            }
            const std::string& value = args[++i];
            if (value == "copy") {
                result.mode = TransferMode::Copy;
            } else if (value == "move") {
                result.mode = TransferMode::Move;
            } else if (value == "sync" || value == "update") {
                result.mode = TransferMode::Sync;
            } else if (value == "mirror") {
                result.mode = TransferMode::Mirror;
            } else {
                result.error = "invalid --mode value: " + value;
                break;
            }
        } else if (arg == "--dst") {
            if (i + 1 >= args.size()) {
                result.error = "--dst requires a destination directory";
                break;
            }
            result.destination = args[++i];
        } else if (arg == "--src") {
            if (i + 1 >= args.size() || is_option(args[i + 1])) {
                result.error = "--src requires at least one source path";
                break;
            }
            while (i + 1 < args.size() && !is_option(args[i + 1])) {
                result.sources.push_back(args[++i]);
            }
        } else if (is_option(arg)) {
            result.error = "unknown option: " + arg;
            break;
        } else {
            result.sources.push_back(arg);
        }
    }
    return result;
}

GuiLaunchOptions parse_launch_args(int argc, const char* const* argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] != nullptr) {
            args.emplace_back(argv[i]);
        }
    }
    return parse_launch_args(args);
}

Config gui_settings_to_config(const GuiSettings& settings) {
    Config config;
    config.profile = settings.profile;
    config.threads = settings.threads;
    config.verify = settings.verify;
    config.preserve_timestamps = settings.preserve_times;
    config.collision = settings.no_overwrite ? CollisionPolicy::Skip : settings.collision;
    config.speed_limit_kbps = settings.speed_limit_kbps;
    config.skip_space_check = settings.skip_space_check;
    config.integration_enabled = settings.integration_enabled;
    config.intercept_paste = settings.intercept_paste;
    return config;
}

void apply_config_to_gui_settings(const Config& config, GuiSettings& settings) {
    settings.profile = config.profile;
    settings.threads = config.threads;
    settings.verify = config.verify;
    settings.preserve_times = config.preserve_timestamps;
    settings.collision = config.collision;
    settings.no_overwrite = config.collision == CollisionPolicy::Skip;
    settings.speed_limit_kbps = config.speed_limit_kbps;
    settings.skip_space_check = config.skip_space_check;
    settings.integration_enabled = config.integration_enabled;
    settings.intercept_paste = config.intercept_paste;
}

// --- TransferQueue ---------------------------------------------------------

void TransferQueue::set_sources(const std::vector<std::string>& sources) {
    std::lock_guard<std::mutex> lock(mutex_);
    items_.clear();
    for (const std::string& source : sources) {
        if (source.empty()) {
            continue;
        }
        const bool duplicate =
            std::any_of(items_.begin(), items_.end(),
                        [&source](const QueuedItem& item) { return item.source == source; });
        if (!duplicate) {
            items_.push_back(QueuedItem{source, false, false});
        }
    }
}

bool TransferQueue::add(const std::string& source) {
    if (source.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const bool duplicate =
        std::any_of(items_.begin(), items_.end(),
                    [&source](const QueuedItem& item) { return item.source == source; });
    if (duplicate) {
        return false;
    }
    items_.push_back(QueuedItem{source, false, false});
    return true;
}

bool TransferQueue::remove_at(std::size_t index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (index >= items_.size() || items_[index].started) {
        return false;
    }
    items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(index));
    return true;
}

bool TransferQueue::skip_at(std::size_t index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (index >= items_.size() || items_[index].started) {
        return false;
    }
    items_[index].skipped = true;
    return true;
}

void TransferQueue::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    items_.clear();
}

std::vector<QueuedItem> TransferQueue::items() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_;
}

std::size_t TransferQueue::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_.size();
}

std::vector<std::string> TransferQueue::pending_sources() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> pending;
    for (const QueuedItem& item : items_) {
        if (!item.started && !item.skipped) {
            pending.push_back(item.source);
        }
    }
    return pending;
}

std::size_t TransferQueue::pending_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t count = 0;
    for (const QueuedItem& item : items_) {
        if (!item.started && !item.skipped) {
            ++count;
        }
    }
    return count;
}

bool TransferQueue::has_pending() const { return pending_count() > 0; }

bool TransferQueue::copyable(const std::string& source) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const QueuedItem& item : items_) {
        if (item.source == source) {
            return !item.skipped;
        }
    }
    return false;
}

void TransferQueue::mark_started(const std::vector<std::string>& sources) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (QueuedItem& item : items_) {
        if (std::find(sources.begin(), sources.end(), item.source) != sources.end()) {
            item.started = true;
        }
    }
}

void TransferQueue::reset_started() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (QueuedItem& item : items_) {
        item.started = false;
    }
}

void TransferViewModel::begin() {
    state_ = CopyState::Running;
    progress_ = ProgressSnapshot{};
    stats_ = CopyStats{};
    speed_history_.clear();
    logs_.clear();
    last_speed_sample_time_ = -1.0;
    last_progress_files_skipped_ = 0;
    last_progress_files_failed_ = 0;
    last_progress_files_verified_ = 0;
}

void TransferViewModel::pause() {
    if (state_ == CopyState::Running) {
        state_ = CopyState::Paused;
    }
}

void TransferViewModel::resume() {
    if (state_ == CopyState::Paused) {
        state_ = CopyState::Running;
    }
}

void TransferViewModel::finish(bool success, bool cancelled) {
    if (cancelled) {
        state_ = CopyState::Cancelled;
    } else if (success) {
        state_ = CopyState::Completed;
    } else {
        state_ = CopyState::Failed;
    }
}

void TransferViewModel::fail() {
    state_ = CopyState::Failed;
}

void TransferViewModel::record_speed_sample(double timestamp, double mib_per_second) {
    if (mib_per_second < 0.0 || !std::isfinite(mib_per_second)) {
        mib_per_second = 0.0;
    }
    speed_history_.push_back(SpeedSample{timestamp, mib_per_second});
    const double cutoff = timestamp - 60.0;
    while (!speed_history_.empty() && speed_history_.front().timestamp < cutoff) {
        speed_history_.erase(speed_history_.begin());
    }
    if (speed_history_.size() > kMaxSpeedSamples) {
        speed_history_.erase(speed_history_.begin(),
                             speed_history_.begin() +
                                 static_cast<std::ptrdiff_t>(
                                     speed_history_.size() - kMaxSpeedSamples));
    }
    last_speed_sample_time_ = timestamp;
}

void TransferViewModel::apply_progress(const ProgressSnapshot& snapshot,
                                       double now_seconds_value) {
    if (snapshot.state != CopyState::Idle || state_ == CopyState::Idle) {
        state_ = snapshot.state;
    }

    if (snapshot.files_skipped > last_progress_files_skipped_) {
        const std::uint64_t delta =
            snapshot.files_skipped - last_progress_files_skipped_;
        add_log(LogLevel::Warning,
                "Skipped " + std::to_string(delta) + " file(s) (" +
                    std::to_string(snapshot.files_skipped) + " total)",
                now_seconds_value);
        last_progress_files_skipped_ = snapshot.files_skipped;
    }
    if (snapshot.files_failed > last_progress_files_failed_) {
        const std::uint64_t delta =
            snapshot.files_failed - last_progress_files_failed_;
        add_log(LogLevel::Error,
                "Failed " + std::to_string(delta) + " file(s) (" +
                    std::to_string(snapshot.files_failed) + " total)",
                now_seconds_value);
        last_progress_files_failed_ = snapshot.files_failed;
    }
    if (snapshot.files_verified > last_progress_files_verified_) {
        const std::uint64_t delta =
            snapshot.files_verified - last_progress_files_verified_;
        add_log(LogLevel::Success,
                "Verified " + std::to_string(delta) + " file(s) (" +
                    std::to_string(snapshot.files_verified) + " total)",
                now_seconds_value);
        last_progress_files_verified_ = snapshot.files_verified;
    }

    if (snapshot.bytes_per_second > 0.0 &&
        (last_speed_sample_time_ < 0.0 ||
         now_seconds_value - last_speed_sample_time_ >= 1.0)) {
        record_speed_sample(now_seconds_value,
                            snapshot.bytes_per_second / (1024.0 * 1024.0));
    }
    progress_ = snapshot;
}

void TransferViewModel::add_log(LogLevel level, std::string message,
                                double now_seconds_value) {
    if (message.empty()) {
        return;
    }
    logs_.push_back(LogEntry{level, now_seconds_value, std::move(message)});
    if (logs_.size() > kMaxLogEntries) {
        logs_.erase(logs_.begin(),
                    logs_.begin() + static_cast<std::ptrdiff_t>(
                                         logs_.size() - kMaxLogEntries));
    }
}

void TransferViewModel::clear_logs() {
    logs_.clear();
}

double TransferViewModel::current_speed_mib() const {
    if (!speed_history_.empty()) {
        return speed_history_.back().mib_per_second;
    }
    return progress_.bytes_per_second / (1024.0 * 1024.0);
}

double TransferViewModel::eta_seconds() const {
    if (state_ == CopyState::Completed || state_ == CopyState::Cancelled ||
        state_ == CopyState::Failed) {
        return 0.0;
    }
    const double speed = current_speed_mib() * 1024.0 * 1024.0;
    if (speed <= 0.0) {
        return 0.0;
    }
    const std::uint64_t done = progress_.bytes_copied + progress_.bytes_skipped;
    if (progress_.total_bytes <= done) {
        return 0.0;
    }
    return static_cast<double>(progress_.total_bytes - done) / speed;
}

double TransferViewModel::progress_fraction() const {
    if (progress_.total_bytes == 0) {
        return state_ == CopyState::Completed ? 1.0 : 0.0;
    }
    const std::uint64_t done = progress_.bytes_copied + progress_.bytes_skipped;
    const double fraction =
        static_cast<double>(done) / static_cast<double>(progress_.total_bytes);
    return std::min(1.0, std::max(0.0, fraction));
}

bool TransferViewModel::can_start() const {
    return !is_active() && !effective_sources(settings_).empty() &&
           !settings_.destination.empty();
}

bool TransferViewModel::is_active() const {
    return state_ == CopyState::Running || state_ == CopyState::Paused ||
           state_ == CopyState::Cancelling;
}

CopyOptions TransferViewModel::to_copy_options() const {
    CopyOptions options;
    options.threads = settings_.threads;
    options.retries = settings_.retries;
    options.retry_wait_ms = settings_.retry_wait_ms;
    options.symlinks = settings_.symlinks;
    options.verify = settings_.verify;
    options.preserve_timestamps = settings_.preserve_times;
    options.overwrite = !settings_.no_overwrite;
    options.dry_run = settings_.dry_run;
    options.excludes = split_patterns(settings_.excludes);
    options.includes = split_patterns(settings_.includes);
    options.collision = settings_.no_overwrite ? CollisionPolicy::Skip
                                               : settings_.collision;
    options.speed_limit_kbps = settings_.speed_limit_kbps;
    options.skip_space_check = settings_.skip_space_check;
    options.available_bytes_override = settings_.available_bytes_override;

    const ProfileDefaults defaults = profile_defaults(settings_.profile);
    if (defaults.threads != 0 && options.threads == 0) {
        options.threads = defaults.threads;
    }
    if (defaults.buffer_size != 0) {
        options.buffer_size = defaults.buffer_size;
    }
    if (defaults.buffer_count != 0) {
        options.buffer_count = defaults.buffer_count;
    }

    switch (settings_.mode) {
        case TransferMode::Copy:
            break;
        case TransferMode::Sync:
            options.sync = true;
            break;
        case TransferMode::Mirror:
            options.sync = true;
            options.mirror = true;
            break;
        case TransferMode::Move:
            options.move = true;
            break;
    }
    return options;
}

std::string TransferViewModel::format_bytes(std::uint64_t bytes) {
    static const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[64];
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%llu B",
                      static_cast<unsigned long long>(bytes));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, units[unit]);
    }
    return buffer;
}

std::string TransferViewModel::format_duration(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0) {
        seconds = 0.0;
    }
    const std::uint64_t total = static_cast<std::uint64_t>(seconds);
    const std::uint64_t hours = total / 3600;
    const std::uint64_t minutes = (total / 60) % 60;
    const std::uint64_t secs = total % 60;
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%02llu:%02llu:%02llu",
                  static_cast<unsigned long long>(hours),
                  static_cast<unsigned long long>(minutes),
                  static_cast<unsigned long long>(secs));
    return buffer;
}

std::string TransferViewModel::format_eta(double seconds) {
    if (!std::isfinite(seconds) || seconds <= 0.0) {
        return "--:--:--";
    }
    return format_duration(seconds);
}

std::string TransferViewModel::format_speed(double mib_per_second) {
    if (!std::isfinite(mib_per_second) || mib_per_second < 0.0) {
        mib_per_second = 0.0;
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.1f MiB/s", mib_per_second);
    return buffer;
}

std::string TransferViewModel::status_text(CopyState state) {
    return to_string(state);
}

GuiController::GuiController() = default;

GuiController::~GuiController() {
    prompt_cancel_.store(true);
    prompt_cv_.notify_all();
    if (coordinator_) {
        coordinator_->cancel();
    }
    join_worker();
}

bool GuiController::start() {
    if (running()) {
        return false;
    }
    if (worker_.joinable()) {
        join_worker();
    }

    std::vector<std::string> sources;
    if (queue_.has_pending()) {
        sources = queue_.pending_sources();
    } else {
        sources = effective_sources(view_.settings());
        if (sources.empty()) {
            view_.add_log(LogLevel::Error,
                          "Source and destination must both be set before starting.");
            return false;
        }
        queue_.set_sources(sources);
        sources = queue_.pending_sources();
    }
    if (view_.settings().destination.empty()) {
        view_.add_log(LogLevel::Error,
                      "Source and destination must both be set before starting.");
        return false;
    }
    if (sources.empty()) {
        view_.add_log(LogLevel::Warning, "Nothing left in the queue to copy.");
        return false;
    }
    batch_mode_ = !view_.settings().sources.empty() || sources.size() > 1;
    if (!batch_mode_) {
        // Batched copies mark rows as they are dequeued (source_started).
        queue_.mark_started(sources);
    }

    const std::string destination = view_.settings().destination;
    CopyOptions options = view_.to_copy_options();
    options.event_callback = [this](const CopyEvent& event) {
        std::lock_guard<std::mutex> lock(event_mutex_);
        if (pending_events_.size() < 4096) {
            pending_events_.push_back(event);
        }
    };
    options.source_gate = [this](const std::string& path) { return queue_.copyable(path); };
    options.source_started = [this](const std::string& path) {
        queue_.mark_started({path});
    };

    prompt_cancel_.store(false);
    if (view_.settings().collision == CollisionPolicy::Ask) {
        collision_ = std::make_shared<CollisionResolver>(
            CollisionPolicy::Ask, [this](const CollisionInfo& info) {
                return wait_for_collision_answer(info);
            });
        options.collision_resolver = collision_;
    } else {
        collision_.reset();
    }
    options.disk_space_confirmation = [this](const DiskSpaceCheck& info) {
        return wait_for_disk_space_answer(info);
    };

    coordinator_.reset(new CopyCoordinator(std::move(options)));
    {
        std::lock_guard<std::mutex> lock(event_mutex_);
        pending_events_.clear();
    }
    view_.begin();
    view_.add_log(LogLevel::Info,
                  std::string("Starting ") + to_string(view_.settings().mode) +
                      " from " + std::to_string(sources.size()) + " source(s) to " +
                      destination);
    result_ok_ = false;
    {
        std::lock_guard<std::mutex> lock(result_mutex_);
        result_stats_ = CopyStats{};
    }
    worker_done_.store(false);
    const bool batch_mode = batch_mode_;
    worker_ = std::thread([this, sources, destination, batch_mode] {
        CopyStats stats;
        bool ok = false;
        try {
            if (batch_mode) {
                ok = coordinator_->copy_paths(sources, destination, stats);
            } else {
                ok = coordinator_->copy_tree(sources.front(), destination, stats);
            }
        } catch (const std::exception& error) {
            stats.errors.push_back(std::string("unexpected exception: ") + error.what());
        } catch (...) {
            stats.errors.push_back("unexpected exception");
        }
        {
            std::lock_guard<std::mutex> lock(result_mutex_);
            result_stats_ = std::move(stats);
            result_ok_ = ok;
        }
        worker_done_.store(true);
    });
    return true;
}

void GuiController::update() {
    if (!coordinator_) {
        return;
    }
    ProgressSnapshot snapshot = coordinator_->progress();
    // The coordinator publishes its terminal state just before copy_tree()
    // returns. Do not expose it to the view until the worker has stored the
    // final stats, otherwise a poller can observe Completed with zero counts.
    const bool terminal = snapshot.state == CopyState::Completed ||
                          snapshot.state == CopyState::Failed ||
                          snapshot.state == CopyState::Cancelled;
    if (!worker_done_.load() && terminal) {
        snapshot.state = CopyState::Running;
    }
    view_.apply_progress(snapshot, now_seconds());
    drain_events();
    if (!worker_done_.load()) {
        return;
    }

    CopyStats stats;
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(result_mutex_);
        stats = result_stats_;
        ok = result_ok_;
    }
    join_worker();
    drain_events();
    const ProgressSnapshot final_snapshot = coordinator_->progress();
    view_.apply_progress(final_snapshot, now_seconds());
    view_.set_stats(stats);
    for (const std::string& error : stats.errors) {
        view_.add_log(LogLevel::Error, error, now_seconds());
    }
    const bool cancelled =
        stats.cancelled || final_snapshot.state == CopyState::Cancelled;
    view_.finish(ok, cancelled);
    view_.add_log(ok ? LogLevel::Success : (cancelled ? LogLevel::Warning : LogLevel::Error),
                  ok ? "Transfer completed successfully."
                     : (cancelled ? "Transfer cancelled." : "Transfer completed with errors."),
                  now_seconds());
    coordinator_.reset();
    // Files dropped or queued while this batch ran start automatically. A
    // pre-flight failure (no files even planned) must not retry in a loop.
    const bool preflight_failure = stats.files_total == 0 && !ok && !stats.errors.empty();
    if (!cancelled && !preflight_failure && queue_.has_pending()) {
        start();
    }
}

void GuiController::pause() {
    if (!coordinator_) {
        return;
    }
    coordinator_->pause();
    view_.pause();
}

void GuiController::resume() {
    if (!coordinator_) {
        return;
    }
    coordinator_->resume();
    view_.resume();
}

void GuiController::cancel() {
    if (!coordinator_) {
        return;
    }
    prompt_cancel_.store(true);
    prompt_cv_.notify_all();
    coordinator_->cancel();
    if (view_.is_active() && !worker_done_.load()) {
        view_.set_state(CopyState::Cancelling);
        view_.add_log(LogLevel::Warning, "Cancellation requested.", now_seconds());
    }
}

bool GuiController::running() const {
    return worker_.joinable() && !worker_done_.load();
}

bool GuiController::enqueue(const std::string& source) {
    if (!queue_.add(source)) {
        return false;
    }
    view_.add_log(LogLevel::Info, "Queued: " + source, now_seconds());
    return true;
}

bool GuiController::enqueue(const std::vector<std::string>& sources) {
    bool added = false;
    for (const std::string& source : sources) {
        added = enqueue(source) || added;
    }
    return added;
}

bool GuiController::remove_queued(std::size_t index) {
    return queue_.remove_at(index);
}

bool GuiController::skip_queued(std::size_t index) {
    return queue_.skip_at(index);
}

void GuiController::clear_queue() { queue_.clear(); }

void GuiController::set_speed_limit_kbps(std::uint64_t kbps) {
    view_.settings().speed_limit_kbps = kbps;
    if (coordinator_) {
        coordinator_->set_speed_limit_kbps(kbps);
    }
}

std::uint64_t GuiController::speed_limit_kbps() const {
    if (coordinator_) {
        return coordinator_->speed_limit_kbps();
    }
    return view_.settings().speed_limit_kbps;
}

GuiController::CollisionPrompt GuiController::collision_prompt() const {
    std::lock_guard<std::mutex> lock(prompt_mutex_);
    return collision_prompt_;
}

GuiController::DiskSpacePrompt GuiController::disk_space_prompt() const {
    std::lock_guard<std::mutex> lock(prompt_mutex_);
    return disk_space_prompt_;
}

void GuiController::answer_collision(CollisionDecision decision, bool apply_to_all) {
    {
        std::lock_guard<std::mutex> lock(prompt_mutex_);
        collision_answer_.decision = decision;
        collision_answer_.apply_to_all = apply_to_all;
        collision_answer_ready_ = true;
    }
    prompt_cv_.notify_all();
}

void GuiController::answer_disk_space(bool proceed) {
    {
        std::lock_guard<std::mutex> lock(prompt_mutex_);
        disk_space_answer_ = proceed;
        disk_space_answer_ready_ = true;
    }
    prompt_cv_.notify_all();
}

CollisionAnswer GuiController::wait_for_collision_answer(const CollisionInfo& info) {
    std::unique_lock<std::mutex> lock(prompt_mutex_);
    if (prompt_cancel_.load()) {
        return CollisionAnswer{CollisionDecision::Skip, false};
    }
    collision_prompt_.active = true;
    collision_prompt_.info = info;
    collision_answer_ready_ = false;
    prompt_cv_.notify_all();
    prompt_cv_.wait(lock, [this] {
        return collision_answer_ready_ || prompt_cancel_.load();
    });
    CollisionAnswer answer;
    if (collision_answer_ready_) {
        answer = collision_answer_;
    } else {
        answer = CollisionAnswer{CollisionDecision::Skip, false};
    }
    collision_prompt_.active = false;
    collision_prompt_.info = CollisionInfo{};
    collision_answer_ready_ = false;
    return answer;
}

bool GuiController::wait_for_disk_space_answer(const DiskSpaceCheck& info) {
    std::unique_lock<std::mutex> lock(prompt_mutex_);
    if (prompt_cancel_.load()) {
        return false;
    }
    disk_space_prompt_.active = true;
    disk_space_prompt_.info = info;
    disk_space_answer_ready_ = false;
    prompt_cv_.notify_all();
    prompt_cv_.wait(lock, [this] {
        return disk_space_answer_ready_ || prompt_cancel_.load();
    });
    const bool proceed = disk_space_answer_ready_ && disk_space_answer_;
    disk_space_prompt_.active = false;
    disk_space_prompt_.info = DiskSpaceCheck{};
    disk_space_answer_ready_ = false;
    return proceed;
}

void GuiController::join_worker() {
    if (worker_.joinable()) {
        worker_.join();
    }
    worker_done_.store(false);
}

void GuiController::drain_events() {
    std::vector<CopyEvent> events;
    {
        std::lock_guard<std::mutex> lock(event_mutex_);
        events.swap(pending_events_);
    }
    for (const CopyEvent& event : events) {
        LogLevel level = LogLevel::Info;
        std::string prefix;
        switch (event.type) {
            case CopyEventType::Copied:
                level = LogLevel::Success;
                prefix = "Copied";
                break;
            case CopyEventType::Skipped:
                level = LogLevel::Warning;
                prefix = "Skipped";
                break;
            case CopyEventType::Failed:
                level = LogLevel::Error;
                prefix = "Failed";
                break;
            case CopyEventType::Verified:
                level = LogLevel::Success;
                prefix = "Verified";
                break;
            case CopyEventType::Deleted:
                level = LogLevel::Warning;
                prefix = "Deleted";
                break;
            case CopyEventType::Moved:
                prefix = "Moved";
                break;
            case CopyEventType::Retry:
                level = LogLevel::Warning;
                prefix = "Retry";
                break;
            case CopyEventType::Renamed:
                level = LogLevel::Info;
                prefix = "Renamed";
                break;
            case CopyEventType::Error:
                level = LogLevel::Error;
                prefix = "Error";
                break;
        }
        std::string message = prefix;
        if (!event.path.empty()) {
            message += ": " + event.path;
        }
        if (!event.message.empty()) {
            message += " (" + event.message + ")";
        }
        view_.add_log(level, std::move(message), now_seconds());
    }
}

}  // namespace dynacopy
