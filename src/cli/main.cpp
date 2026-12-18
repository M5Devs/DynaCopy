// DynaCopy - ultra-fast cross-platform file copy engine
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Minimal command line front end:
//   dynacopy <source> <destination> [options]

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#if !defined(__STDC_FORMAT_MACROS)
#define __STDC_FORMAT_MACROS
#endif
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <string>
#include <thread>
#include <vector>

#include "dynacopy/dynacopy.h"

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

const char* kProgramName = "dynacopy";

volatile std::sig_atomic_t g_interrupted = 0;

void print_usage(std::FILE* out) {
    std::fprintf(out,
                 "DynaCopy %s - parallel file tree copier\n\n"
                 "Usage: %s <source> <destination> [options]\n\n"
                 "Options:\n"
                 "  --threads N          Worker threads (default: hardware concurrency)\n"
                 "  --retries N          Retries for transient errors (default: 3)\n"
                 "  --wait MS            Delay between retries in ms (default: 500)\n"
                 "  --symlinks MODE      skip | preserve | follow (default: platform)\n"
                 "  --no-overwrite       Skip files that already exist\n"
                 "  --no-preserve-times  Do not restore source timestamps\n"
                 "  --sync, --update     Skip files already present with equal size and\n"
                 "                       same-or-newer modification time\n"
                 "  --mirror             Sync, then delete destination extras (filter-aware)\n"
                 "  --move               Delete source files/dirs after successful copies\n"
                 "  --verify             Compare xxHash64 of source and destination\n"
                 "  --collision MODE     overwrite | skip | newer | rename | cancel\n"
                 "  --speed-limit RATE   Cap throughput (for example 500K, 10M; 0 = off)\n"
                 "  --skip-space-check   Copy even when the destination looks too small\n"
                 "  --profile NAME       legacy_hdd | balanced_ssd | nvme_beast | custom\n"
                 "  --config PATH        Load defaults from PATH instead of dynacopy.ini\n"
                 "  --no-config          Ignore the saved dynacopy.ini defaults\n"
                 "  --save-config        Persist the effective settings after this run\n"
                 "  --exclude PATTERN    Exclude matching paths (repeatable)\n"
                 "  --include PATTERN    Only copy matching paths (repeatable whitelist)\n"
                 "  --dry-run            Plan and report without changing the filesystem\n"
                 "  -q, --quiet          Only print the final summary and errors\n"
                 "  --                   Treat the remaining arguments as paths\n"
                 "  -h, --help           Show this help and exit\n"
                 "  -V, --version        Show version and exit\n",
                 DYNACOPY_VERSION_STRING, kProgramName);
}

std::string human_bytes(std::uint64_t bytes) {
    static const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < (sizeof(units) / sizeof(units[0]))) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[64];
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%" PRIu64 " %s", bytes, units[unit]);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, units[unit]);
    }
    return std::string(buffer);
}

bool parse_uint(const char* text, unsigned long minimum, unsigned long maximum,
                unsigned& out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || value < minimum || value > maximum) {
        return false;
    }
    out = static_cast<unsigned>(value);
    return true;
}

bool parse_symlink_policy(const std::string& text, dynacopy::SymlinkPolicy& out) {
    if (text == "skip") {
        out = dynacopy::SymlinkPolicy::Skip;
        return true;
    }
    if (text == "preserve" || text == "copylink" || text == "copy") {
        out = dynacopy::SymlinkPolicy::CopyLink;
        return true;
    }
    if (text == "follow" || text == "dereference") {
        out = dynacopy::SymlinkPolicy::Dereference;
        return true;
    }
    return false;
}

#if defined(_WIN32)
std::string wide_to_utf8(const wchar_t* text) {
    if (text == nullptr) {
        return std::string();
    }
    const int length = static_cast<int>(std::wcslen(text));
    if (length == 0) {
        return std::string();
    }
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0,
                                             nullptr, nullptr);
    if (needed <= 0) {
        return std::string();
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text, length, &out[0], needed, nullptr, nullptr);
    return out;
}

BOOL WINAPI console_ctrl_handler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
        g_interrupted = 1;
        return TRUE;
    }
    return FALSE;
}
#else
extern "C" void posix_signal_handler(int) { g_interrupted = 1; }
#endif

}  // namespace

int run(const std::vector<std::string>& args) {
#if defined(_WIN32)
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCP(CP_UTF8);
    ::SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
#else
    std::signal(SIGINT, posix_signal_handler);
    std::signal(SIGTERM, posix_signal_handler);
#endif

    const int argc = static_cast<int>(args.size());
    std::vector<std::string> positional;
    unsigned threads = 0;
    unsigned retries = 3;
    unsigned wait_ms = 500;
    dynacopy::SymlinkPolicy symlinks = dynacopy::default_symlink_policy();
    bool preserve_times = true;
    bool overwrite = true;
    bool quiet = false;
    bool sync = false;
    bool mirror = false;
    bool move = false;
    bool verify = false;
    bool dry_run = false;
    std::vector<std::string> excludes;
    std::vector<std::string> includes;

    // M7: defaults may come from dynacopy.ini; explicit flags win.
    bool threads_set = false;
    bool verify_set = false;
    bool preserve_set = false;
    bool collision_set = false;
    bool speed_set = false;
    bool skip_space_set = false;
    dynacopy::CollisionPolicy collision = dynacopy::CollisionPolicy::Overwrite;
    std::uint64_t speed_limit_kbps = 0;
    bool skip_space_check = false;
    bool no_config = false;
    bool save_config = false;
    std::string config_path;
    dynacopy::HardwareProfile profile = dynacopy::HardwareProfile::Custom;
    bool profile_set = false;

    auto next_value = [&](int& index, const char* option) -> const char* {
        if (index + 1 >= argc) {
            std::fprintf(stderr, "error: %s requires a value\n", option);
            return nullptr;
        }
        return args[static_cast<std::size_t>(++index)].c_str();
    };

    for (int i = 1; i < argc; ++i) {
        const std::string& arg = args[static_cast<std::size_t>(i)];
        if (arg == "-h" || arg == "--help") {
            print_usage(stdout);
            return 0;
        }
        if (arg == "-V" || arg == "--version") {
            std::printf("DynaCopy %s\n", DYNACOPY_VERSION_STRING);
            return 0;
        }
        if (arg == "-q" || arg == "--quiet") {
            quiet = true;
            continue;
        }
        if (arg == "--no-preserve-times") {
            preserve_times = false;
            preserve_set = true;
            continue;
        }
        if (arg == "--no-overwrite") {
            overwrite = false;
            continue;
        }
        if (arg == "--sync" || arg == "--update") {
            sync = true;
            continue;
        }
        if (arg == "--mirror") {
            mirror = true;
            sync = true;
            continue;
        }
        if (arg == "--move") {
            move = true;
            continue;
        }
        if (arg == "--verify") {
            verify = true;
            verify_set = true;
            continue;
        }
        if (arg == "--dry-run") {
            dry_run = true;
            continue;
        }
        if (arg == "--skip-space-check") {
            skip_space_check = true;
            skip_space_set = true;
            continue;
        }
        if (arg == "--no-config") {
            no_config = true;
            continue;
        }
        if (arg == "--save-config") {
            save_config = true;
            continue;
        }
        if (arg == "--config" || arg == "--collision" || arg == "--speed-limit" ||
            arg == "--profile") {
            const char* value = next_value(i, arg.c_str());
            if (value == nullptr || *value == '\0') {
                std::fprintf(stderr, "error: %s requires a value\n", arg.c_str());
                return 2;
            }
            if (arg == "--config") {
                config_path = value;
            } else if (arg == "--collision") {
                dynacopy::CollisionPolicy parsed;
                if (!dynacopy::parse_collision_policy(value, parsed) ||
                    parsed == dynacopy::CollisionPolicy::Ask) {
                    std::fprintf(stderr,
                                 "error: --collision must be overwrite, skip, newer, "
                                 "rename or cancel\n");
                    return 2;
                }
                collision = parsed;
                collision_set = true;
            } else if (arg == "--speed-limit") {
                if (!dynacopy::parse_rate_kbps(value, speed_limit_kbps)) {
                    std::fprintf(stderr,
                                 "error: --speed-limit needs a rate like 500K or 10M\n");
                    return 2;
                }
                speed_set = true;
            } else {
                if (!dynacopy::parse_hardware_profile(value, profile)) {
                    std::fprintf(stderr,
                                 "error: --profile must be legacy_hdd, balanced_ssd, "
                                 "nvme_beast or custom\n");
                    return 2;
                }
                profile_set = true;
            }
            continue;
        }
        if (arg == "--exclude" || arg == "--include") {
            const char* value = next_value(i, arg.c_str());
            if (value == nullptr || *value == '\0') {
                std::fprintf(stderr, "error: %s requires a pattern\n", arg.c_str());
                return 2;
            }
            if (arg == "--exclude") {
                excludes.emplace_back(value);
            } else {
                includes.emplace_back(value);
            }
            continue;
        }
        if (arg == "--threads") {
            const char* value = next_value(i, "--threads");
            if (value == nullptr || !parse_uint(value, 1, 4096, threads)) {
                std::fprintf(stderr, "error: --threads requires an integer in 1..4096\n");
                return 2;
            }
            threads_set = true;
            continue;
        }
        if (arg == "--retries") {
            const char* value = next_value(i, "--retries");
            if (value == nullptr || !parse_uint(value, 0, 1000, retries)) {
                std::fprintf(stderr, "error: --retries requires an integer in 0..1000\n");
                return 2;
            }
            continue;
        }
        if (arg == "--wait") {
            const char* value = next_value(i, "--wait");
            if (value == nullptr || !parse_uint(value, 0, 3600000, wait_ms)) {
                std::fprintf(stderr, "error: --wait requires milliseconds in 0..3600000\n");
                return 2;
            }
            continue;
        }
        if (arg == "--symlinks") {
            const char* value = next_value(i, "--symlinks");
            if (value == nullptr || !parse_symlink_policy(value, symlinks)) {
                std::fprintf(stderr,
                             "error: --symlinks must be skip, preserve or follow\n");
                return 2;
            }
            continue;
        }

        const std::string threads_prefix = "--threads=";
        const std::string retries_prefix = "--retries=";
        const std::string wait_prefix = "--wait=";
        const std::string symlinks_prefix = "--symlinks=";
        if (arg.compare(0, threads_prefix.size(), threads_prefix) == 0) {
            if (!parse_uint(arg.c_str() + threads_prefix.size(), 1, 4096, threads)) {
                std::fprintf(stderr, "error: --threads requires an integer in 1..4096\n");
                return 2;
            }
            threads_set = true;
            continue;
        }
        if (arg.compare(0, retries_prefix.size(), retries_prefix) == 0) {
            if (!parse_uint(arg.c_str() + retries_prefix.size(), 0, 1000, retries)) {
                std::fprintf(stderr, "error: --retries requires an integer in 0..1000\n");
                return 2;
            }
            continue;
        }
        if (arg.compare(0, wait_prefix.size(), wait_prefix) == 0) {
            if (!parse_uint(arg.c_str() + wait_prefix.size(), 0, 3600000, wait_ms)) {
                std::fprintf(stderr, "error: --wait requires milliseconds in 0..3600000\n");
                return 2;
            }
            continue;
        }
        if (arg.compare(0, symlinks_prefix.size(), symlinks_prefix) == 0) {
            if (!parse_symlink_policy(arg.substr(symlinks_prefix.size()), symlinks)) {
                std::fprintf(stderr,
                             "error: --symlinks must be skip, preserve or follow\n");
                return 2;
            }
            continue;
        }
        const std::string collision_prefix = "--collision=";
        const std::string speed_prefix = "--speed-limit=";
        const std::string profile_prefix = "--profile=";
        const std::string config_prefix = "--config=";
        if (arg.compare(0, config_prefix.size(), config_prefix) == 0) {
            config_path = arg.substr(config_prefix.size());
            continue;
        }
        if (arg.compare(0, collision_prefix.size(), collision_prefix) == 0) {
            dynacopy::CollisionPolicy parsed;
            if (!dynacopy::parse_collision_policy(arg.substr(collision_prefix.size()),
                                                  parsed) ||
                parsed == dynacopy::CollisionPolicy::Ask) {
                std::fprintf(stderr,
                             "error: --collision must be overwrite, skip, newer, "
                             "rename or cancel\n");
                return 2;
            }
            collision = parsed;
            collision_set = true;
            continue;
        }
        if (arg.compare(0, speed_prefix.size(), speed_prefix) == 0) {
            if (!dynacopy::parse_rate_kbps(arg.substr(speed_prefix.size()),
                                           speed_limit_kbps)) {
                std::fprintf(stderr,
                             "error: --speed-limit needs a rate like 500K or 10M\n");
                return 2;
            }
            speed_set = true;
            continue;
        }
        if (arg.compare(0, profile_prefix.size(), profile_prefix) == 0) {
            if (!dynacopy::parse_hardware_profile(arg.substr(profile_prefix.size()),
                                                  profile)) {
                std::fprintf(stderr,
                             "error: --profile must be legacy_hdd, balanced_ssd, "
                             "nvme_beast or custom\n");
                return 2;
            }
            profile_set = true;
            continue;
        }
        const std::string exclude_prefix = "--exclude=";
        const std::string include_prefix = "--include=";
        if (arg.compare(0, exclude_prefix.size(), exclude_prefix) == 0) {
            const std::string pattern = arg.substr(exclude_prefix.size());
            if (pattern.empty()) {
                std::fprintf(stderr, "error: --exclude requires a pattern\n");
                return 2;
            }
            excludes.push_back(pattern);
            continue;
        }
        if (arg.compare(0, include_prefix.size(), include_prefix) == 0) {
            const std::string pattern = arg.substr(include_prefix.size());
            if (pattern.empty()) {
                std::fprintf(stderr, "error: --include requires a pattern\n");
                return 2;
            }
            includes.push_back(pattern);
            continue;
        }
        if (arg == "--") {
            for (++i; i < argc; ++i) {
                positional.push_back(args[static_cast<std::size_t>(i)]);
            }
            break;
        }
        if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%s'\n", arg.c_str());
            print_usage(stderr);
            return 2;
        }
        positional.push_back(arg);
    }

    if (positional.size() != 2) {
        print_usage(stderr);
        return 2;
    }

    dynacopy::Config config;
    bool config_loaded = false;
    if (!no_config) {
        const std::string path = config_path.empty() ? dynacopy::default_config_path()
                                                     : config_path;
        config_loaded = dynacopy::load_config_file(path, config, nullptr);
    }
    if (profile_set) {
        dynacopy::apply_profile(config, profile);
        config_loaded = true;
    }
    if (!threads_set) {
        threads = config.threads;
        if (threads == 0) {
            threads = dynacopy::profile_defaults(config.profile).threads;
        }
    }
    if (!verify_set) {
        verify = config.verify;
    }
    if (!preserve_set) {
        preserve_times = config.preserve_timestamps;
    }
    if (!collision_set) {
        collision = overwrite ? config.collision : dynacopy::CollisionPolicy::Skip;
    }
    if (collision == dynacopy::CollisionPolicy::Ask) {
        // The CLI never prompts; keep the documented overwrite default.
        collision = dynacopy::CollisionPolicy::Overwrite;
    }
    if (!speed_set) {
        speed_limit_kbps = config.speed_limit_kbps;
    }
    if (!skip_space_set) {
        skip_space_check = config.skip_space_check;
    }

    dynacopy::CopyOptions options;
    options.threads = threads;
    options.preserve_timestamps = preserve_times;
    options.overwrite = overwrite;
    options.retries = retries;
    options.retry_wait_ms = wait_ms;
    options.symlinks = symlinks;
    options.sync = sync;
    options.mirror = mirror;
    options.move = move;
    options.verify = verify;
    options.dry_run = dry_run;
    options.excludes = excludes;
    options.includes = includes;
    options.collision = collision;
    options.speed_limit_kbps = speed_limit_kbps;
    options.skip_space_check = skip_space_check;
    if (config_loaded || profile_set) {
        const dynacopy::ProfileDefaults defaults =
            dynacopy::profile_defaults(config.profile);
        if (defaults.buffer_size != 0) {
            options.buffer_size = defaults.buffer_size;
        }
        if (defaults.buffer_count != 0) {
            options.buffer_count = defaults.buffer_count;
        }
    }

    if (save_config) {
        config.profile = profile_set ? profile : config.profile;
        config.threads = threads;
        config.verify = verify;
        config.preserve_timestamps = preserve_times;
        config.collision = collision;
        config.speed_limit_kbps = speed_limit_kbps;
        config.skip_space_check = skip_space_check;
        const std::string path = config_path.empty() ? dynacopy::default_config_path()
                                                     : config_path;
        if (!dynacopy::save_config_file(path, config)) {
            std::fprintf(stderr, "warning: could not save configuration to %s\n",
                         path.c_str());
        }
    }

    dynacopy::CopyCoordinator coordinator(options);
    dynacopy::CopyStats stats;

    if (g_interrupted != 0) {
        std::fprintf(stderr, "copy cancelled\n");
        return 130;
    }

    // SIGINT/SIGTERM handlers only set a flag; this watcher translates it into
    // a cooperative cancel so the engine can stop between chunks cleanly.
    std::atomic<bool> watcher_stop{false};
    std::thread watcher([&coordinator, &watcher_stop] {
        while (!watcher_stop.load()) {
            if (g_interrupted != 0 &&
                coordinator.state() != dynacopy::CopyState::Idle) {
                coordinator.cancel();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
    });

    struct WatcherGuard {
        std::atomic<bool>& stop;
        std::thread& thread;
        ~WatcherGuard() {
            stop.store(true);
            if (thread.joinable()) {
                try {
                    thread.join();
                } catch (...) {
                }
            }
        }
    } watcher_guard{watcher_stop, watcher};
    (void)watcher_guard;

    const bool ok = coordinator.copy_tree(positional[0], positional[1], stats);

    watcher_stop.store(true);
    if (watcher.joinable()) {
        watcher.join();
    }

    const double seconds = stats.elapsed_seconds > 0.0 ? stats.elapsed_seconds : 0.0;
    const double throughput =
        seconds > 0.0 ? static_cast<double>(stats.bytes_copied) / seconds : 0.0;

    if (stats.cancelled) {
        std::fprintf(stderr, "copy cancelled\n");
    }

    if (!quiet) {
        if (dry_run) {
            std::printf("Dry run: would copy %" PRIu64 " files, %" PRIu64
                        " links, %s\n",
                        stats.files_copied, stats.symlinks_copied,
                        human_bytes(stats.bytes_copied).c_str());
            std::printf("Would skip %" PRIu64 " entries (%s), create %" PRIu64
                        " dirs, delete %" PRIu64 " files / %" PRIu64
                        " dirs; State: %s\n",
                        stats.files_skipped + stats.symlinks_skipped,
                        human_bytes(stats.bytes_skipped).c_str(), stats.dirs_created,
                        stats.files_deleted, stats.dirs_deleted,
                        dynacopy::to_string(coordinator.state()));
        } else {
            std::printf("Copied %" PRIu64 " files, %" PRIu64
                        " links, %s in %.3f s (%.1f MiB/s)\n",
                        stats.files_copied, stats.symlinks_copied,
                        human_bytes(stats.bytes_copied).c_str(), seconds,
                        throughput / (1024.0 * 1024.0));
            std::printf("Directories: %" PRIu64 "  Skipped: %" PRIu64
                        " (%s)  Deleted: %" PRIu64 " files / %" PRIu64
                        " dirs  Verified: %" PRIu64 "  Failed: %" PRIu64
                        "  State: %s\n",
                        stats.dirs_created,
                        stats.files_skipped + stats.symlinks_skipped,
                        human_bytes(stats.bytes_skipped).c_str(), stats.files_deleted,
                        stats.dirs_deleted, stats.files_verified, stats.files_failed,
                        dynacopy::to_string(coordinator.state()));
        }
    } else {
        if (dry_run) {
            std::printf("dry-run: %" PRIu64 " files, %s, %" PRIu64
                        " files deleted, %" PRIu64 " failed\n",
                        stats.files_copied, human_bytes(stats.bytes_copied).c_str(),
                        stats.files_deleted, stats.files_failed);
        } else {
            std::printf("%" PRIu64 " files, %" PRIu64 " links, %s, %" PRIu64
                        " deleted, %" PRIu64 " verified, %" PRIu64 " failed\n",
                        stats.files_copied, stats.symlinks_copied,
                        human_bytes(stats.bytes_copied).c_str(), stats.files_deleted,
                        stats.files_verified, stats.files_failed);
        }
    }

    if (!stats.errors.empty()) {
        std::fprintf(stderr, "%" PRIu64 " error(s):\n",
                     static_cast<std::uint64_t>(stats.errors.size()));
        for (const std::string& message : stats.errors) {
            std::fprintf(stderr, "  %s\n", message.c_str());
        }
    }

    if (stats.cancelled || g_interrupted != 0) {
        return 130;
    }
    return ok ? 0 : 1;
}

int main(int argc, char** argv) {
    std::vector<std::string> args;
#if defined(_WIN32)
    int wide_argc = 0;
    LPWSTR* wide_argv = ::CommandLineToArgvW(::GetCommandLineW(), &wide_argc);
    if (wide_argv != nullptr) {
        args.reserve(static_cast<std::size_t>(wide_argc));
        for (int i = 0; i < wide_argc; ++i) {
            args.push_back(wide_to_utf8(wide_argv[i]));
        }
        ::LocalFree(reinterpret_cast<HLOCAL>(wide_argv));
    }
#endif
    if (args.empty()) {
        for (int i = 0; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }
    }
    try {
        return run(args);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "fatal: %s\n", error.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "fatal: unknown error\n");
        return 1;
    }
}
