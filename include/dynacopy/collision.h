// DynaCopy - destination collision policies.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// When a destination file already exists the copy engine consults a
// CollisionPolicy. The interactive policy (Ask) forwards each conflict to a
// caller-supplied callback; the callback runs on a worker thread and must be
// thread-safe. CollisionResolver serialises those calls and implements the
// "apply to all remaining conflicts" behaviour without extra locking in the
// caller.

#ifndef DYNACOPY_COLLISION_H
#define DYNACOPY_COLLISION_H

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace dynacopy {

enum class CollisionPolicy {
    Ask,              ///< Ask the callback for every conflict (GUI mode).
    Overwrite,        ///< Replace the destination (CLI default).
    OverwriteIfNewer, ///< Replace only when the source is newer.
    Skip,             ///< Keep the existing destination.
    Rename,           ///< Copy alongside as "name (1).ext".
    Cancel            ///< Abort the transfer.
};

inline const char* to_string(CollisionPolicy policy) {
    switch (policy) {
        case CollisionPolicy::Ask:              return "ask";
        case CollisionPolicy::Overwrite:        return "overwrite";
        case CollisionPolicy::OverwriteIfNewer: return "newer";
        case CollisionPolicy::Skip:             return "skip";
        case CollisionPolicy::Rename:           return "rename";
        case CollisionPolicy::Cancel:           return "cancel";
    }
    return "overwrite";
}

bool parse_collision_policy(const std::string& text, CollisionPolicy& out);

enum class CollisionDecision {
    Overwrite,
    OverwriteIfNewer,
    Skip,
    Rename,
    Cancel
};

/// Everything a dialog needs to describe one conflict.
struct CollisionInfo {
    std::string source;
    std::string destination;
    std::uint64_t source_size = 0;
    std::uint64_t destination_size = 0;
    std::int64_t source_mtime_sec = 0;
    std::int64_t destination_mtime_sec = 0;
    std::uint32_t source_mtime_nsec = 0;
    std::uint32_t destination_mtime_nsec = 0;

    bool destination_is_newer() const;
};

/// Answer returned by an Ask callback. Setting @p apply_to_all makes the
/// resolver remember @p decision for the rest of the transfer.
struct CollisionAnswer {
    CollisionDecision decision = CollisionDecision::Overwrite;
    bool apply_to_all = false;
};

using CollisionCallback = std::function<CollisionAnswer(const CollisionInfo&)>;

/// Outcome of resolving one conflict: the decision plus the destination path
/// the copy should target (only different for Rename).
struct CollisionResolution {
    CollisionDecision decision = CollisionDecision::Overwrite;
    std::string target;
};

/// "file.txt" -> "file (1).txt", "archive.tar.gz" -> "archive.tar (1).gz".
std::string collision_rename_path(const std::string& path, unsigned index);

/// First non-existing "name (n).ext" starting at n = 1.
std::string next_available_rename_path(const std::string& path);

/// Thread-safe collision policy evaluator shared by all copy workers.
class CollisionResolver {
public:
    explicit CollisionResolver(CollisionPolicy policy = CollisionPolicy::Overwrite,
                               CollisionCallback callback = CollisionCallback());

    CollisionResolver(const CollisionResolver&) = delete;
    CollisionResolver& operator=(const CollisionResolver&) = delete;

    /// Resolves one conflict. Blocks in the callback for Ask. Never throws
    /// (a throwing callback is treated as Skip and reported as a skip).
    CollisionResolution resolve(const CollisionInfo& info);

    void set_policy(CollisionPolicy policy);
    CollisionPolicy policy() const;

    /// Forces @p decision for every subsequent conflict (the "Apply to all"
    /// checkbox). Callable from any thread, including from inside a callback.
    void apply_to_all(CollisionDecision decision);
    void clear_apply_to_all();
    bool apply_to_all_active() const;

private:
    CollisionResolution compute_locked(const CollisionInfo& info);
    std::string rename_target_locked(const std::string& destination);

    mutable std::recursive_mutex mutex_;
    CollisionPolicy policy_;
    CollisionCallback callback_;
    bool sticky_ = false;
    CollisionDecision sticky_decision_ = CollisionDecision::Overwrite;
};

}  // namespace dynacopy

#endif  // DYNACOPY_COLLISION_H
