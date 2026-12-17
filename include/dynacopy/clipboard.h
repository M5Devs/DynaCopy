// DynaCopy - clipboard file-list reader and parser.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Parsers are deliberately platform-neutral so the Windows CF_HDROP and Linux
// x-special/gnome-copied-files / x-kde-cutselection formats can be tested
// without a display or a real clipboard.

#ifndef DYNACOPY_CLIPBOARD_H
#define DYNACOPY_CLIPBOARD_H

#include <string>
#include <vector>

namespace dynacopy {
namespace clipboard {

enum class Operation {
    Copy,
    Move,
    Unknown
};

struct Files {
    std::vector<std::string> paths;
    Operation operation = Operation::Unknown;
};

/// Maps the Windows CFSTR_PREFERREDDROPEFFECT DWORD to copy/move.
Operation operation_from_dropeffect(unsigned long effect);

/// Decodes a file:// URI to a local path. Returns an empty string for
/// non-file URIs.
std::string file_uri_to_path(const std::string& uri);

/// Parses an RFC 2483 text/uri-list payload. file:// URIs are decoded to local
/// paths; non-file URIs are ignored. Blank lines and # comments are skipped.
bool parse_uri_list(const std::string& payload, std::vector<std::string>& paths);

/// Parses x-special/gnome-copied-files ("copy" or "cut" header + URI list).
bool parse_gnome_copied_files(const std::string& payload, Files& files);

/// Parses application/x-kde-cutselection (KDE's cut/copy selection format).
bool parse_kde_cutselection(const std::string& payload, Files& files);

/// Reads the native clipboard. Returns false when no file list is available.
/// The error is human-readable and may be empty when the clipboard is simply
/// empty.
bool read_files(Files& files, std::string& error);

}  // namespace clipboard
}  // namespace dynacopy

#endif  // DYNACOPY_CLIPBOARD_H
