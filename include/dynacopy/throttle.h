// DynaCopy - live bandwidth throttling.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A thread-safe token bucket shared by every copy worker. The limit can be
// changed while a transfer is running; blocked workers wake up, re-read the
// limit and either continue immediately (limit raised or removed) or keep
// waiting (limit lowered). Waits poll the cancellation predicate so cancel()
// never hangs behind a long throttle sleep.

#ifndef DYNACOPY_THROTTLE_H
#define DYNACOPY_THROTTLE_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>

namespace dynacopy {

class BandwidthThrottler {
public:
    static constexpr std::uint64_t kKiB = 1024;

    /// @p limit_kbps is in KiB/s; 0 means unlimited.
    explicit BandwidthThrottler(std::uint64_t limit_kbps = 0);

    BandwidthThrottler(const BandwidthThrottler&) = delete;
    BandwidthThrottler& operator=(const BandwidthThrottler&) = delete;

    /// Changes the limit live. 0 disables throttling. Wakes blocked workers.
    void set_limit_kbps(std::uint64_t limit_kbps);
    std::uint64_t limit_kbps() const;
    bool unlimited() const;

    /// Blocks until @p bytes may be transferred. Returns false as soon as
    /// @p cancelled returns true; returns true immediately when unlimited.
    bool consume(std::uint64_t bytes,
                 const std::function<bool()>& cancelled = std::function<bool()>());

    /// Restores a full burst and clears the byte counter.
    void reset();

    /// Total bytes passed through consume() since construction or reset().
    std::uint64_t bytes_consumed() const;

private:
    double bytes_per_second() const;
    double capacity_locked() const;
    void refill_locked();
    bool wait_locked(std::unique_lock<std::mutex>& lock, double needed,
                     const std::function<bool()>& cancelled);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::uint64_t limit_kbps_ = 0;
    double tokens_ = 0.0;
    std::uint64_t consumed_ = 0;
    std::chrono::steady_clock::time_point last_refill_;
};

}  // namespace dynacopy

#endif  // DYNACOPY_THROTTLE_H
