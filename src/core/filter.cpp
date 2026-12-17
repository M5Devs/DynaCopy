// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/filter.h"

#include <cstdint>
#include <functional>
#include <utility>

namespace dynacopy {
namespace {

std::string ascii_lower_copy(std::string text) {
#if defined(_WIN32)
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
#endif
    return text;
}

std::string normalize_separators(std::string text) {
    for (char& ch : text) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    while (text.rfind("./", 0) == 0) {
        text.erase(0, 2);
    }
    while (!text.empty() && text.front() == '/') {
        text.erase(text.begin());
    }
    std::string collapsed;
    collapsed.reserve(text.size());
    for (char ch : text) {
        if (ch == '/' && !collapsed.empty() && collapsed.back() == '/') {
            continue;
        }
        collapsed.push_back(ch);
    }
    while (!collapsed.empty() && collapsed.back() == '/') {
        collapsed.pop_back();
    }
    return ascii_lower_copy(std::move(collapsed));
}

bool glob_match(const std::string& pattern, const std::string& text) {
    if (pattern.empty()) {
        return text.empty();
    }
    const std::size_t width = text.size() + 1;
    std::vector<std::int8_t> memo((pattern.size() + 1) * width, -1);
    std::function<bool(std::size_t, std::size_t)> match =
        [&](std::size_t p, std::size_t t) -> bool {
        const std::size_t index = p * width + t;
        if (memo[index] != -1) {
            return memo[index] != 0;
        }

        bool result = false;
        if (p == pattern.size()) {
            result = t == text.size();
        } else if (pattern[p] == '*' && p + 1 < pattern.size() &&
                   pattern[p + 1] == '*') {
            const std::size_t next = p + 2;
            if (next < pattern.size() && pattern[next] == '/') {
                // "**/" can match zero directory components.
                result = match(next + 1, t);
            }
            if (!result) {
                result = match(next, t);
            }
            if (!result && t < text.size()) {
                result = match(p, t + 1);
            }
        } else if (pattern[p] == '*') {
            result = match(p + 1, t);
            if (!result && t < text.size() && text[t] != '/') {
                result = match(p, t + 1);
            }
        } else if (pattern[p] == '?') {
            result = t < text.size() && text[t] != '/' && match(p + 1, t + 1);
        } else {
            result = t < text.size() && pattern[p] == text[t] && match(p + 1, t + 1);
        }

        memo[index] = result ? 1 : 0;
        return result;
    };
    return match(0, 0);
}

bool match_segment(const std::string& pattern, const std::string& path) {
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = path.find('/', start);
        const std::size_t length =
            (end == std::string::npos ? path.size() : end) - start;
        if (glob_match(pattern, path.substr(start, length))) {
            return true;
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return false;
}

}  // namespace

GlobMatcher::GlobMatcher(std::vector<std::string> patterns) {
    patterns_.reserve(patterns.size());
    for (std::string& raw : patterns) {
        for (char& ch : raw) {
            if (ch == '\\') {
                ch = '/';
            }
        }
        bool directory_only = !raw.empty() && raw.back() == '/';
        while (!raw.empty() && raw.back() == '/') {
            raw.pop_back();
        }
        while (raw.rfind("./", 0) == 0) {
            raw.erase(0, 2);
        }
        while (!raw.empty() && raw.front() == '/') {
            raw.erase(raw.begin());
        }
        if (raw.empty() || raw == ".") {
            continue;
        }
        Pattern pattern;
        pattern.text = ascii_lower_copy(std::move(raw));
        pattern.directory_only = directory_only;
        pattern.has_slash = pattern.text.find('/') != std::string::npos;
        patterns_.push_back(std::move(pattern));
    }
}

bool GlobMatcher::matches(const std::string& path) const {
    if (patterns_.empty()) {
        return false;
    }
    const std::string normalized = normalize_separators(path);
    if (normalized.empty()) {
        return false;
    }

    for (const Pattern& pattern : patterns_) {
        if (!pattern.has_slash) {
            if (match_segment(pattern.text, normalized)) {
                return true;
            }
            continue;
        }
        if (glob_match(pattern.text, normalized)) {
            return true;
        }
        if (pattern.text.size() > 3 &&
            pattern.text.compare(pattern.text.size() - 3, 3, "/**") == 0 &&
            glob_match(pattern.text.substr(0, pattern.text.size() - 3), normalized)) {
            return true;
        }
        if (pattern.directory_only) {
            // A directory pattern also protects every descendant. Test the
            // path's directory prefixes so "build/" matches "build/out/x".
            std::string prefix = normalized;
            for (;;) {
                const std::size_t slash = prefix.find_last_of('/');
                if (slash == std::string::npos) {
                    break;
                }
                prefix.resize(slash);
                if (!prefix.empty() && glob_match(pattern.text, prefix)) {
                    return true;
                }
            }
        }
    }
    return false;
}

PathFilter::PathFilter(std::vector<std::string> includes,
                       std::vector<std::string> excludes)
    : includes_(std::move(includes)), excludes_(std::move(excludes)) {}

bool PathFilter::excluded(const std::string& relative_path) const {
    return excludes_.matches(relative_path);
}

bool PathFilter::selected(const std::string& relative_path) const {
    if (excluded(relative_path)) {
        return false;
    }
    return includes_.empty() || includes_.matches(relative_path);
}

bool PathFilter::protected_from_mirror(const std::string& relative_path) const {
    if (excluded(relative_path)) {
        return true;
    }
    return !includes_.empty() && !includes_.matches(relative_path);
}

}  // namespace dynacopy
