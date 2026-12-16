// Tests for ThreadPool: execution, idle tracking, shutdown, exception safety.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <stdexcept>

#include "dynacopy/thread_pool.h"
#include "test_support.h"

int main() {
    TEST_BEGIN("thread_pool");

    {
        dynacopy::ThreadPool pool(4);
        CHECK_EQ(pool.thread_count(), 4);
        std::atomic<int> counter{0};
        for (int i = 0; i < 1000; ++i) {
            CHECK(pool.submit([&counter] { counter.fetch_add(1); }));
        }
        pool.wait_idle();
        CHECK_EQ(counter.load(), 1000);
        CHECK_EQ(pool.pending(), 0);
    }

    {
        dynacopy::ThreadPool pool(0);
        CHECK(pool.thread_count() >= 1);
        std::atomic<int> counter{0};
        pool.submit([&counter] { counter.fetch_add(1); });
        pool.wait_idle();
        CHECK_EQ(counter.load(), 1);
    }

    {
        dynacopy::ThreadPool pool(2);
        std::atomic<int> counter{0};
        pool.submit([] { throw std::runtime_error("boom"); });
        for (int i = 0; i < 10; ++i) {
            pool.submit([&counter] { counter.fetch_add(1); });
        }
        pool.wait_idle();
        CHECK_EQ(counter.load(), 10);
    }

    {
        dynacopy::ThreadPool pool(1);
        pool.shutdown();
        CHECK(!pool.submit([] {}));
        CHECK_EQ(pool.thread_count(), 0);
    }

    {
        std::atomic<int> counter{0};
        {
            dynacopy::ThreadPool pool(3);
            for (int i = 0; i < 500; ++i) {
                pool.submit([&counter] { counter.fetch_add(1); });
            }
        }
        CHECK_EQ(counter.load(), 500);
    }

    TEST_END("thread_pool");
}
