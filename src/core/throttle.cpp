// DynaCopy - live bandwidth throttler implementation.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/throttle.h"

#include <algorithm>

namespace dynacopy {
namespace {

// Wait slices keep cancellation latency bounded even for very low limits.
constexpr std::chrono::milliseconds kCancelPollInterval{10};

}  // namespace

BandwidthThrottler::BandwidthThrottler(std::uint64_t limit_kbps)
    : limit_kbps_(limit_kbps), last_refill_(std::chrono::steady_clock::now()) {
    std::lock_guard<std::mutex> lock(mutex_);
    tokens_ = capacity_locked();
}

double BandwidthThrottler::bytes_per_second() const {
    return static_cast<double>(limit_kbps_) * static_cast<double>(kKiB);
}

double BandwidthThrottler::capacity_locked() const {
    if (limit_kbps_ == 0) {
        return 0.0;
    }
    // A tenth of a second of traffic, clamped to a sane window. Small enough
    // that a low limit is honoured, large enough to avoid syscall-per-byte.
    const double capacity = bytes_per_second() * 0.1;
    return std::max(16.0 * 1024.0, std::min(capacity, 16.0 * 1024.0 * 1024.0));
}

void BandwidthThrottler::refill_locked() {
    const auto now = std::chrono::steady_clock::now();
    if (limit_kbps_ != 0) {
        const double elapsed =
            std::chrono::duration<double>(now - last_refill_).count();
        if (elapsed > 0.0) {
            tokens_ = std::min(capacity_locked(), tokens_ + elapsed * bytes_per_second());
        }
    }
    last_refill_ = now;
}

void BandwidthThrottler::set_limit_kbps(std::uint64_t limit_kbps) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        limit_kbps_ = limit_kbps;
        if (limit_kbps_ == 0) {
            tokens_ = 0.0;
        } else {
            tokens_ = std::min(tokens_, capacity_locked());
        }
        last_refill_ = std::chrono::steady_clock::now();
    }
    cv_.notify_all();
}

std::uint64_t BandwidthThrottler::limit_kbps() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return limit_kbps_;
}

bool BandwidthThrottler::unlimited() const { return limit_kbps() == 0; }

bool BandwidthThrottler::consume(std::uint64_t bytes,
                                 const std::function<bool()>& cancelled) {
    if (bytes == 0) {
        return true;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    double remaining = static_cast<double>(bytes);
    while (remaining > 0.5) {
        if (limit_kbps_ == 0) {
            consumed_ += bytes;
            return true;
        }
        if (cancelled && cancelled()) {
            return false;
        }
        refill_locked();
        const double capacity = capacity_locked();
        const double need = std::min(remaining, capacity);
        if (tokens_ >= need) {
            tokens_ -= need;
            remaining -= need;
            continue;
        }
        if (!wait_locked(lock, need - tokens_, cancelled)) {
            return false;
        }
    }
    consumed_ += bytes;
    return true;
}

bool BandwidthThrottler::wait_locked(std::unique_lock<std::mutex>& lock, double needed,
                                     const std::function<bool()>& cancelled) {
    const double rate = bytes_per_second();
    if (rate <= 0.0) {
        return true;
    }
    const double seconds = needed / rate;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::duration<double>(seconds));
    for (;;) {
        if (cancelled && cancelled()) {
            return false;
        }
        if (limit_kbps_ == 0) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return true;
        }
        cv_.wait_for(lock, kCancelPollInterval);
        refill_locked();
        if (tokens_ >= needed) {
            return true;
        }
    }
}

void BandwidthThrottler::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    tokens_ = capacity_locked();
    consumed_ = 0;
    last_refill_ = std::chrono::steady_clock::now();
}

std::uint64_t BandwidthThrottler::bytes_consumed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return consumed_;
}

}  // namespace dynacopy
