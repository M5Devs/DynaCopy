// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Retry policy and interruptible waiting, shared by the copy engine.

#ifndef DYNACOPY_RETRY_H
#define DYNACOPY_RETRY_H

#include <functional>

#include "dynacopy/types.h"

namespace dynacopy {

struct RetryPolicy {
    /// Additional attempts after the first one.
    unsigned retries = 3;
    /// Delay between attempts.
    unsigned wait_ms = 500;
};

/// Sleeps for @p ms in short slices. Calls @p should_cancel before each slice
/// and blocks in @p pause_gate while the operation is paused. Returns false if
/// cancellation was requested (or the gate reports cancellation).
bool interruptible_wait(unsigned ms,
                        const std::function<bool()>& should_cancel,
                        const std::function<bool()>& pause_gate);

/// Called before a transient failure is retried. @p attempt is the 1-based
/// number of the failed attempt.
using RetryCallback = std::function<void(unsigned attempt, const Error& error)>;

/// Runs @p operation up to (retries + 1) times while it fails with a transient
/// error (ErrorCode::Busy). Returns true on success; on final failure
/// @p last_error holds the most recent error. Cancellation short-circuits.
bool run_with_retries(const RetryPolicy& policy,
                      const std::function<bool(Error&)>& operation,
                      const std::function<bool()>& should_cancel,
                      const std::function<bool()>& pause_gate,
                      Error& last_error,
                      const RetryCallback& on_retry = RetryCallback{});

}  // namespace dynacopy

#endif  // DYNACOPY_RETRY_H
