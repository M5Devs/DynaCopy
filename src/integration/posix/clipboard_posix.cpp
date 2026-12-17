// DynaCopy - X11/Wayland clipboard reader.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/clipboard.h"

#include <cstdio>
#include <string>
#include <vector>

namespace dynacopy {
namespace clipboard {
namespace {

std::string run_command(const std::string& command) {
    std::FILE* pipe = ::popen(command.c_str(), "r");
    if (pipe == nullptr) {
        return std::string();
    }
    std::string output;
    char buffer[4096];
    while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        output += buffer;
    }
    ::pclose(pipe);
    return output;
}

}  // namespace

bool read_files(Files& files, std::string& error) {
    files = Files{};
    error.clear();
    const std::string commands[] = {
        "wl-paste --type x-special/gnome-copied-files 2>/dev/null",
        "wl-paste --type application/x-kde-cutselection 2>/dev/null",
        "wl-paste --type text/uri-list 2>/dev/null",
        "xclip -selection clipboard -t x-special/gnome-copied-files -o 2>/dev/null",
        "xclip -selection clipboard -t application/x-kde-cutselection -o 2>/dev/null",
        "xclip -selection clipboard -t text/uri-list -o 2>/dev/null",
        "xsel --clipboard --output 2>/dev/null",
    };
    Operation pending_operation = Operation::Unknown;
    for (const std::string& command : commands) {
        const std::string payload = run_command(command);
        if (payload.empty()) {
            continue;
        }
        Files parsed;
        if (parse_gnome_copied_files(payload, parsed) ||
            parse_kde_cutselection(payload, parsed)) {
            if (!parsed.paths.empty()) {
                files = parsed;
                return true;
            }
            // Some KDE/GNOME versions put only the copy/cut header in this
            // format and the actual URIs in text/uri-list.
            pending_operation = parsed.operation;
            continue;
        }
        std::vector<std::string> paths;
        if (parse_uri_list(payload, paths)) {
            files.paths = paths;
            files.operation = pending_operation != Operation::Unknown
                                  ? pending_operation
                                  : Operation::Copy;
            return true;
        }
    }
    error = "no file list found on the clipboard (install xclip, xsel, or wl-paste)";
    return false;
}

}  // namespace clipboard
}  // namespace dynacopy
