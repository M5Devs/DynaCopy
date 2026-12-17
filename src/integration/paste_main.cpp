// DynaCopy - "Paste with DynaCopy" helper.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reads the file manager clipboard (CF_HDROP on Windows, GNOME/KDE/X11 URI
// formats on POSIX) and launches dynacopy-gui with --auto-start. The destination
// defaults to --dst, DYNACOPY_DST, or the current directory.

#include "dynacopy/clipboard.h"
#include "dynacopy/dynacopy.h"

#include "launcher.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

void usage() {
    std::printf(
        "Usage: dynacopy-paste [--dst <directory>]\n"
        "Reads file URIs from the clipboard and starts a DynaCopy transfer.\n");
}

std::string current_directory() {
    char buffer[4096];
#if defined(_WIN32)
    if (::GetCurrentDirectoryA(sizeof(buffer), buffer) != 0) {
        return std::string(buffer);
    }
#else
    if (::getcwd(buffer, sizeof(buffer)) != nullptr) {
        return std::string(buffer);
    }
#endif
    return std::string(".");
}

}  // namespace

int main(int argc, char** argv) {
    std::string destination;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        }
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("DynaCopy paste helper %s\n", DYNACOPY_VERSION_STRING);
            return 0;
        }
        if (std::strcmp(argv[i], "--dst") == 0 && i + 1 < argc) {
            destination = argv[++i];
        } else if (argv[i][0] == '-') {
            std::fprintf(stderr, "dynacopy-paste: unknown option %s\n", argv[i]);
            return 2;
        } else {
            destination = argv[i];
        }
    }
    if (destination.empty()) {
        const char* env = std::getenv("DYNACOPY_DST");
        destination = env != nullptr ? std::string(env) : current_directory();
    }
    if (destination.compare(0, 7, "file://") == 0) {
        const std::string decoded = dynacopy::clipboard::file_uri_to_path(destination);
        if (!decoded.empty()) {
            destination = decoded;
        }
    }

    dynacopy::clipboard::Files files;
    std::string error;
    if (!dynacopy::clipboard::read_files(files, error)) {
        std::fprintf(stderr, "dynacopy-paste: %s\n",
                     error.empty() ? "no files on the clipboard" : error.c_str());
        return 1;
    }
    const std::string app_dir =
        dynacopy::integration::launcher::executable_directory(argv[0]);
    if (!dynacopy::integration::launcher::launch_gui(
            app_dir, files.paths, destination,
            files.operation == dynacopy::clipboard::Operation::Move, error)) {
        std::fprintf(stderr, "dynacopy-paste: %s\n", error.c_str());
        return 1;
    }
    return 0;
}
