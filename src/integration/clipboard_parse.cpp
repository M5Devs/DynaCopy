// DynaCopy - platform-neutral clipboard format parsers.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/clipboard.h"

#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

namespace dynacopy {
namespace clipboard {
namespace {

std::vector<std::string> split_lines(const std::string& payload) {
    std::vector<std::string> lines;
    std::string current;
    for (char ch : payload) {
        if (ch == '\n' || ch == '\r') {
            if (!current.empty()) {
                lines.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        lines.push_back(current);
    }
    return lines;
}

std::string trim(const std::string& value) {
    std::size_t begin = 0;
    std::size_t end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) {
        ++begin;
    }
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(value[end - 1]))) {
        --end;
    }
    return value.substr(begin, end - begin);
}

int hex_digit(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

std::string percent_decode(const std::string& value) {
    std::string out;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%' && i + 2 < value.size()) {
            const int high = hex_digit(value[i + 1]);
            const int low = hex_digit(value[i + 2]);
            if (high >= 0 && low >= 0) {
                out.push_back(static_cast<char>((high << 4) | low));
                i += 2;
                continue;
            }
        }
        out.push_back(value[i]);
    }
    return out;
}

std::string uri_to_path_impl(const std::string& uri) {
    std::string value = trim(uri);
    if (value.size() < 7 || value.compare(0, 7, "file://") != 0) {
        return std::string();
    }
    value.erase(0, 7);
    if (value.compare(0, 9, "localhost") == 0) {
        value.erase(0, 9);
    }
    if (value.size() >= 3 && value[0] == '/' &&
        std::isalpha(static_cast<unsigned char>(value[1])) && value[2] == ':') {
        value.erase(0, 1);
    }
#if defined(_WIN32)
    const bool drive_path =
        value.size() >= 2 && std::isalpha(static_cast<unsigned char>(value[0])) &&
        value[1] == ':';
    if (!value.empty() && value[0] != '/' && value[0] != '\\' && !drive_path) {
        // file://server/share is a UNC path, not a drive-relative one.
        value.insert(0, "\\\\");
    }
    for (char& ch : value) {
        if (ch == '/') {
            ch = '\\';
        }
    }
#endif
    return percent_decode(value);
}

bool parse_header(const std::string& payload, Files& files) {
    const std::vector<std::string> lines = split_lines(payload);
    if (lines.empty()) {
        return false;
    }
    const std::string header = trim(lines.front());
    if (header == "copy" || header == "Copy" || header == "COPY") {
        files.operation = Operation::Copy;
    } else if (header == "cut" || header == "Cut" || header == "CUT" ||
               header == "move" || header == "Move" || header == "MOVE") {
        files.operation = Operation::Move;
    } else {
        return false;
    }
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const std::string line = trim(lines[i]);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::string path = uri_to_path_impl(line);
        if (!path.empty()) {
            files.paths.push_back(path);
        }
    }
    return true;
}

}  // namespace

std::string file_uri_to_path(const std::string& uri) {
    return uri_to_path_impl(uri);
}

Operation operation_from_dropeffect(unsigned long effect) {
    constexpr unsigned long kCopy = 1;
    constexpr unsigned long kMove = 2;
    if ((effect & kMove) != 0) {
        return Operation::Move;
    }
    if ((effect & kCopy) != 0) {
        return Operation::Copy;
    }
    return Operation::Unknown;
}

bool parse_uri_list(const std::string& payload, std::vector<std::string>& paths) {
    bool any = false;
    for (const std::string& line : split_lines(payload)) {
        const std::string value = trim(line);
        if (value.empty() || value[0] == '#') {
            continue;
        }
        const std::string path = uri_to_path_impl(value);
        if (!path.empty()) {
            paths.push_back(path);
            any = true;
        }
    }
    return any;
}

bool parse_gnome_copied_files(const std::string& payload, Files& files) {
    return parse_header(payload, files);
}

bool parse_kde_cutselection(const std::string& payload, Files& files) {
    // KDE writes the same copy/cut header followed by file URIs. Some versions
    // write only the header; that is still useful for choosing copy vs move.
    return parse_header(payload, files);
}

}  // namespace clipboard
}  // namespace dynacopy
