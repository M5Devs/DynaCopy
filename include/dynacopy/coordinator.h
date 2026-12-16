// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// High-level copy orchestration: scan -> create tree -> dispatch -> collect.

#ifndef DYNACOPY_COORDINATOR_H
#define DYNACOPY_COORDINATOR_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dynacopy {

struct CopyOptions {
    /// Worker threads. 0 selects hardware concurrency.
    unsigned threads = 0;
    /// Size of each pooled I/O buffer in bytes (rounded up to page size).
    std::size_t buffer_size = 1u << 20;  // 1 MiB
    /// Number of pooled buffers. 0 derives a value from the thread count.
    std::size_t buffer_count = 0;
    /// Restore access/modification times on files and directories.
    bool preserve_timestamps = true;
    /// Overwrite existing destination files.
    bool overwrite = true;
};

struct CopyStats {
    std::uint64_t files_copied = 0;
    std::uint64_t files_failed = 0;
    std::uint64_t files_skipped = 0;
    std::uint64_t dirs_created = 0;
    std::uint64_t bytes_copied = 0;
    double elapsed_seconds = 0.0;
    std::vector<std::string> errors;
};

class CopyCoordinator {
public:
    explicit CopyCoordinator(CopyOptions options = CopyOptions{});
    ~CopyCoordinator();

    CopyCoordinator(const CopyCoordinator&) = delete;
    CopyCoordinator& operator=(const CopyCoordinator&) = delete;

    const CopyOptions& options() const { return options_; }

    /// Recursively copies @p source into @p destination, populating @p stats.
    /// Returns true when every file was copied successfully.
    bool copy_tree(const std::string& source,
                   const std::string& destination,
                   CopyStats& stats);

private:
    CopyOptions options_;
};

}  // namespace dynacopy

#endif  // DYNACOPY_COORDINATOR_H
