// DynaCopy - destination collision policy implementation.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/collision.h"

#include <algorithm>
#include <cctype>
#include <string>

#include "dynacopy/platform.h"

namespace dynacopy {
namespace {

constexpr unsigned kMaxRenameProbes = 100000;

std::string lowercase(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

}  // namespace

bool parse_collision_policy(const std::string& text, CollisionPolicy& out) {
    const std::string value = lowercase(text);
    if (value == "ask" || value == "prompt") {
        out = CollisionPolicy::Ask;
        return true;
    }
    if (value == "overwrite" || value == "replace" || value == "yes") {
        out = CollisionPolicy::Overwrite;
        return true;
    }
    if (value == "newer" || value == "if-newer" || value == "overwrite-if-newer") {
        out = CollisionPolicy::OverwriteIfNewer;
        return true;
    }
    if (value == "skip" || value == "no" || value == "no-overwrite") {
        out = CollisionPolicy::Skip;
        return true;
    }
    if (value == "rename" || value == "keep-both") {
        out = CollisionPolicy::Rename;
        return true;
    }
    if (value == "cancel" || value == "abort") {
        out = CollisionPolicy::Cancel;
        return true;
    }
    return false;
}

bool CollisionInfo::destination_is_newer() const {
    if (destination_mtime_sec != source_mtime_sec) {
        return destination_mtime_sec > source_mtime_sec;
    }
    return destination_mtime_nsec >= source_mtime_nsec;
}

std::string collision_rename_path(const std::string& path, unsigned index) {
    if (index == 0 || path.empty()) {
        return path;
    }
    const std::string parent = pal::path_parent(path);
    const std::string name = pal::path_filename(path);
    if (name.empty()) {
        return path;
    }

    std::string stem = name;
    std::string extension;
    const std::size_t dot = name.rfind('.');
    // A leading dot marks a hidden file, not an extension (".bashrc").
    if (dot != std::string::npos && dot != 0) {
        stem = name.substr(0, dot);
        extension = name.substr(dot);
    }
    const std::string renamed =
        stem + " (" + std::to_string(index) + ")" + extension;
    if (parent.empty() || parent == path) {
        return renamed;
    }
    return pal::path_join(parent, renamed);
}

std::string next_available_rename_path(const std::string& path) {
    for (unsigned index = 1; index < kMaxRenameProbes; ++index) {
        const std::string candidate = collision_rename_path(path, index);
        if (!pal::path_exists(candidate)) {
            return candidate;
        }
    }
    // Pathological directory: fall back to a high, still-unique suffix.
    return collision_rename_path(path, kMaxRenameProbes);
}

CollisionResolver::CollisionResolver(CollisionPolicy policy,
                                     CollisionCallback callback)
    : policy_(policy), callback_(std::move(callback)) {}

CollisionResolution CollisionResolver::resolve(const CollisionInfo& info) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return compute_locked(info);
}

CollisionResolution CollisionResolver::compute_locked(const CollisionInfo& info) {
    CollisionResolution result;
    result.target = info.destination;

    CollisionDecision decision = CollisionDecision::Overwrite;
    if (sticky_) {
        decision = sticky_decision_;
    } else {
        switch (policy_) {
            case CollisionPolicy::Ask: {
                if (!callback_) {
                    decision = CollisionDecision::Skip;
                    break;
                }
                CollisionAnswer answer;
                try {
                    answer = callback_(info);
                } catch (...) {
                    answer = CollisionAnswer{};
                    answer.decision = CollisionDecision::Skip;
                }
                decision = answer.decision;
                if (answer.apply_to_all) {
                    sticky_ = true;
                    sticky_decision_ = decision;
                }
                break;
            }
            case CollisionPolicy::Overwrite:
                decision = CollisionDecision::Overwrite;
                break;
            case CollisionPolicy::OverwriteIfNewer:
                decision = CollisionDecision::OverwriteIfNewer;
                break;
            case CollisionPolicy::Skip:
                decision = CollisionDecision::Skip;
                break;
            case CollisionPolicy::Rename:
                decision = CollisionDecision::Rename;
                break;
            case CollisionPolicy::Cancel:
                decision = CollisionDecision::Cancel;
                break;
        }
    }

    result.decision = decision;
    if (decision == CollisionDecision::Rename) {
        result.target = rename_target_locked(info.destination);
    }
    return result;
}

std::string CollisionResolver::rename_target_locked(const std::string& destination) {
    return next_available_rename_path(destination);
}

void CollisionResolver::set_policy(CollisionPolicy policy) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    policy_ = policy;
}

CollisionPolicy CollisionResolver::policy() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return policy_;
}

void CollisionResolver::apply_to_all(CollisionDecision decision) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    sticky_ = true;
    sticky_decision_ = decision;
}

void CollisionResolver::clear_apply_to_all() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    sticky_ = false;
}

bool CollisionResolver::apply_to_all_active() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return sticky_;
}

}  // namespace dynacopy
