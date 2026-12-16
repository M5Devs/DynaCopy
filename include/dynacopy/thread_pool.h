// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Fixed-size worker pool with an unbounded FIFO task queue.

#ifndef DYNACOPY_THREAD_POOL_H
#define DYNACOPY_THREAD_POOL_H

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace dynacopy {

class ThreadPool {
public:
    /// Starts @p thread_count workers. A value of 0 selects the hardware
    /// concurrency (falling back to 1 when it cannot be determined).
    explicit ThreadPool(std::size_t thread_count);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    /// Enqueues a task. Ignored (returns false) after shutdown has begun.
    bool submit(std::function<void()> task);

    /// Blocks until the queue is empty and no task is executing.
    void wait_idle();

    /// Stops accepting tasks, lets queued work drain, and joins workers.
    /// Idempotent.
    void shutdown();

    std::size_t thread_count() const { return threads_.size(); }

    /// Number of queued plus currently executing tasks.
    std::size_t pending() const;

private:
    void worker_loop();

    mutable std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable idle_cv_;
    std::deque<std::function<void()>> tasks_;
    std::vector<std::thread> threads_;
    std::size_t active_ = 0;
    bool stopping_ = false;
};

/// Hardware concurrency, clamped to at least 1.
std::size_t default_thread_count();

}  // namespace dynacopy

#endif  // DYNACOPY_THREAD_POOL_H
