// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Lightweight path filters for include/exclude globs.

#ifndef DYNACOPY_FILTER_H
#define DYNACOPY_FILTER_H

#include <string>
#include <vector>

namespace dynacopy {

/// Glob matcher supporting `*`, `?`, `**`, and directory patterns ending in
/// `/`. Paths use `/` separators; `\` is accepted as an input separator and
/// normalized. Matching is case-insensitive on Windows.
class GlobMatcher {
public:
    GlobMatcher() = default;
    explicit GlobMatcher(std::vector<std::string> patterns);

    bool empty() const { return patterns_.empty(); }
    bool matches(const std::string& path) const;

private:
    struct Pattern {
        std::string text;
        bool directory_only = false;
        bool has_slash = false;
    };

    std::vector<Pattern> patterns_;
};

/// Include/exclude policy. Include patterns form a whitelist when non-empty;
/// exclude patterns always win. Directory patterns protect the whole subtree
/// for mirror deletion.
class PathFilter {
public:
    PathFilter() = default;
    PathFilter(std::vector<std::string> includes, std::vector<std::string> excludes);

    bool has_includes() const { return includes_.empty() == false; }
    bool excluded(const std::string& relative_path) const;
    bool selected(const std::string& relative_path) const;

    /// True when a destination path must be preserved during mirror pruning.
    /// Excluded paths and paths outside a non-empty include whitelist are
    /// protected, so filters cannot accidentally wipe destination-only data.
    bool protected_from_mirror(const std::string& relative_path) const;

    const GlobMatcher& includes() const { return includes_; }
    const GlobMatcher& excludes() const { return excludes_; }

private:
    GlobMatcher includes_;
    GlobMatcher excludes_;
};

}  // namespace dynacopy

#endif  // DYNACOPY_FILTER_H
