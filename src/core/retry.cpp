// DynaCopy - ultra-fast cross-platform file copy engine
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/retry.h"

#include <chrono>
#include <cstdint>
#include <thread>

namespace dynacopy {
namespace {

constexpr unsigned kWaitSliceMs = 20;

}  // namespace

bool interruptible_wait(unsigned ms,
                        const std::function<bool()>& should_cancel,
                        const std::function<bool()>& pause_gate) {
    if (should_cancel && should_cancel()) {
        return false;
    }
    if (pause_gate && !pause_gate()) {
        return false;
    }
    unsigned remaining = ms;
    while (remaining > 0) {
        if (should_cancel && should_cancel()) {
            return false;
        }
        const unsigned slice = remaining < kWaitSliceMs ? remaining : kWaitSliceMs;
        std::this_thread::sleep_for(std::chrono::milliseconds(slice));
        remaining -= slice;
    }
    if (should_cancel && should_cancel()) {
        return false;
    }
    return true;
}

bool run_with_retries(const RetryPolicy& policy,
                      const std::function<bool(Error&)>& operation,
                      const std::function<bool()>& should_cancel,
                      const std::function<bool()>& pause_gate,
                      Error& last_error,
                      const RetryCallback& on_retry) {
    const std::uint64_t attempts =
        static_cast<std::uint64_t>(policy.retries) + 1;
    last_error.clear();
    for (std::uint64_t attempt = 0; attempt < attempts; ++attempt) {
        if (should_cancel && should_cancel()) {
            last_error.code = ErrorCode::Cancelled;
            last_error.message = "cancelled";
            return false;
        }

        Error err;
        if (operation(err)) {
            last_error.clear();
            return true;
        }
        last_error = err;

        if (err.code == ErrorCode::Cancelled || !is_transient_error(err.code)) {
            return false;
        }
        if (attempt + 1 >= attempts) {
            return false;
        }
        if (on_retry) {
            on_retry(static_cast<unsigned>(attempt + 1), err);
        }
        if (!interruptible_wait(policy.wait_ms, should_cancel, pause_gate)) {
            last_error.code = ErrorCode::Cancelled;
            last_error.message = "cancelled";
            return false;
        }
    }
    return false;
}

}  // namespace dynacopy
