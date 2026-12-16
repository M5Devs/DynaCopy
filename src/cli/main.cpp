// DynaCopy - ultra-fast cross-platform file copy engine
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Minimal command line front end: dynacopy <source> <destination> [--threads N]

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "dynacopy/dynacopy.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace {

const char* kProgramName = "dynacopy";

void print_usage(std::FILE* out) {
    std::fprintf(out,
                 "DynaCopy %s - parallel file tree copier\n\n"
                 "Usage: %s <source> <destination> [options]\n\n"
                 "Options:\n"
                 "  --threads N     Worker threads (default: hardware concurrency)\n"
                 "  --no-preserve-times\n"
                 "                  Do not restore source timestamps\n"
                 "  -q, --quiet     Only print the final summary and errors\n"
                 "  -h, --help      Show this help and exit\n"
                 "  -V, --version   Show version and exit\n",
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
        std::snprintf(buffer, sizeof(buffer), "%llu %s",
                      static_cast<unsigned long long>(bytes), units[unit]);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, units[unit]);
    }
    return std::string(buffer);
}

bool parse_threads(const char* text, unsigned& out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || value == 0 || value > 4096) {
        return false;
    }
    out = static_cast<unsigned>(value);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    ::SetConsoleOutputCP(CP_UTF8);
#endif

    std::vector<std::string> positional;
    unsigned threads = 0;
    bool preserve_times = true;
    bool quiet = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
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
            continue;
        }
        if (arg == "--threads") {
            if (i + 1 >= argc || !parse_threads(argv[++i], threads)) {
                std::fprintf(stderr, "error: --threads requires a positive integer\n");
                return 2;
            }
            continue;
        }
        const std::string threads_prefix = "--threads=";
        if (arg.compare(0, threads_prefix.size(), threads_prefix) == 0) {
            if (!parse_threads(arg.c_str() + threads_prefix.size(), threads)) {
                std::fprintf(stderr, "error: --threads requires a positive integer\n");
                return 2;
            }
            continue;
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

    dynacopy::CopyOptions options;
    options.threads = threads;
    options.preserve_timestamps = preserve_times;

    dynacopy::CopyCoordinator coordinator(options);
    dynacopy::CopyStats stats;
    const bool ok = coordinator.copy_tree(positional[0], positional[1], stats);

    const double seconds = stats.elapsed_seconds > 0.0 ? stats.elapsed_seconds : 0.0;
    const double throughput =
        seconds > 0.0 ? static_cast<double>(stats.bytes_copied) / seconds : 0.0;

    if (!quiet) {
        std::printf("Copied %llu files, %s in %.3f s (%.1f MiB/s)\n",
                    static_cast<unsigned long long>(stats.files_copied),
                    human_bytes(stats.bytes_copied).c_str(), seconds,
                    throughput / (1024.0 * 1024.0));
        std::printf("Directories: %llu  Skipped: %llu  Failed: %llu\n",
                    static_cast<unsigned long long>(stats.dirs_created),
                    static_cast<unsigned long long>(stats.files_skipped),
                    static_cast<unsigned long long>(stats.files_failed));
    } else {
        std::printf("%llu files, %s, %llu failed\n",
                    static_cast<unsigned long long>(stats.files_copied),
                    human_bytes(stats.bytes_copied).c_str(),
                    static_cast<unsigned long long>(stats.files_failed));
    }

    if (!stats.errors.empty()) {
        std::fprintf(stderr, "%zu error(s):\n", stats.errors.size());
        for (const std::string& message : stats.errors) {
            std::fprintf(stderr, "  %s\n", message.c_str());
        }
    }

    return ok ? 0 : 1;
}
