// DynaCopy - optional POSIX clipboard watcher.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Linux does not expose a portable global keyboard hook. The opt-in agent
// watches the X11/Wayland clipboard and launches DynaCopy when a new file list
// appears. It can also be used as a one-shot helper from a desktop shortcut:
//   dynacopy-paste-active --dst "$PWD"

#include "dynacopy/clipboard.h"
#include "dynacopy/dynacopy.h"

#include "launcher.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {

volatile std::sig_atomic_t g_stop = 0;

void handle_signal(int) {
    g_stop = 1;
}

void usage() {
    std::printf(
        "Usage: dynacopy-agent [--watch|--once] [--dst <directory>]\n"
        "Watches the clipboard for file lists and launches dynacopy-gui.\n"
        "Linux shortcut alternative: dynacopy-paste-active --dst \"$PWD\".\n");
}

std::string destination_arg(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--dst") == 0) {
            return argv[i + 1];
        }
    }
    const char* env = std::getenv("DYNACOPY_DST");
    if (env != nullptr && *env != '\0') {
        std::string value(env);
        if (value.compare(0, 7, "file://") == 0) {
            const std::string decoded = dynacopy::clipboard::file_uri_to_path(value);
            if (!decoded.empty()) {
                return decoded;
            }
        }
        return value;
    }
    char buffer[4096];
    if (::getcwd(buffer, sizeof(buffer)) != nullptr) {
        return std::string(buffer);
    }
    return std::string(".");
}

std::string fingerprint(const std::vector<std::string>& paths) {
    std::string value;
    for (const std::string& path : paths) {
        value += path;
        value.push_back('\n');
    }
    return value;
}

bool process_once(const std::string& app_dir, const std::string& destination) {
    dynacopy::clipboard::Files files;
    std::string error;
    if (!dynacopy::clipboard::read_files(files, error)) {
        return false;
    }
    if (!dynacopy::integration::launcher::launch_gui(
            app_dir, files.paths, destination,
            files.operation == dynacopy::clipboard::Operation::Move, error)) {
        std::fprintf(stderr, "dynacopy-agent: %s\n", error.c_str());
        return false;
    }
    std::printf("dynacopy-agent: launched %zu item(s) into %s\n", files.paths.size(),
                destination.c_str());
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    bool watch = false;
    bool once = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        }
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("DynaCopy agent %s\n", DYNACOPY_VERSION_STRING);
            return 0;
        }
        if (std::strcmp(argv[i], "--watch") == 0) {
            watch = true;
        } else if (std::strcmp(argv[i], "--once") == 0) {
            once = true;
        }
    }
    if (!watch && !once) {
        watch = true;
    }
    const std::string destination = destination_arg(argc, argv);
    const std::string app_dir =
        dynacopy::integration::launcher::executable_directory(argv[0]);

    if (once) {
        return process_once(app_dir, destination) ? 0 : 1;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::string last;
    while (!g_stop) {
        dynacopy::clipboard::Files files;
        std::string error;
        if (dynacopy::clipboard::read_files(files, error)) {
            const std::string current = fingerprint(files.paths);
            if (!current.empty() && current != last) {
                last = current;
                process_once(app_dir, destination);
            }
        }
        for (int i = 0; i < 10 && !g_stop; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    return 0;
}
