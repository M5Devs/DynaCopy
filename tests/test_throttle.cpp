// DynaCopy - M7 bandwidth throttler tests (rate, live changes, cancellation).
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "dynacopy/coordinator.h"
#include "dynacopy/platform.h"
#include "dynacopy/throttle.h"
#include "test_support.h"

namespace {

using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

constexpr std::uint64_t kKiB = 1024;
constexpr std::uint64_t kMiB = 1024 * 1024;

std::string join(const std::string& root, const std::string& child) {
    return dynacopy::pal::path_join(root, child);
}

}  // namespace

int main() {
    TEST_BEGIN("test_throttle");

    // --- Unlimited ---------------------------------------------------------
    {
        dynacopy::BandwidthThrottler throttler;
        CHECK(throttler.unlimited());
        CHECK_EQ(throttler.limit_kbps(), 0);
        const Clock::time_point start = Clock::now();
        CHECK(throttler.consume(16 * kMiB));
        CHECK(seconds_since(start) < 0.5);
        CHECK_EQ(throttler.bytes_consumed(), 16 * kMiB);
    }

    // --- Sustained rate ----------------------------------------------------
    {
        dynacopy::BandwidthThrottler throttler(512);  // 512 KiB/s
        CHECK(!throttler.unlimited());
        const Clock::time_point start = Clock::now();
        CHECK(throttler.consume(256 * kKiB));
        const double elapsed = seconds_since(start);
        // 51.2 KiB burst, then ~205 KiB at 512 KiB/s => ~0.4 s.
        CHECK(elapsed >= 0.25);
        CHECK(elapsed < 5.0);
        CHECK_EQ(throttler.bytes_consumed(), 256 * kKiB);
    }

    // --- Live limit removal wakes blocked workers --------------------------
    {
        dynacopy::BandwidthThrottler throttler(64);  // 64 KiB/s
        std::atomic<bool> done{false};
        std::thread worker([&throttler, &done] {
            throttler.consume(1 * kMiB);
            done.store(true);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        CHECK(!done.load());
        const Clock::time_point start = Clock::now();
        throttler.set_limit_kbps(0);
        worker.join();
        CHECK(done.load());
        CHECK(seconds_since(start) < 1.5);
        CHECK_EQ(throttler.limit_kbps(), 0);
    }

    // --- Live limit change is honoured ------------------------------------
    {
        dynacopy::BandwidthThrottler throttler(1024);
        std::atomic<bool> done{false};
        std::thread worker([&throttler, &done] {
            throttler.consume(4 * kMiB);
            done.store(true);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(!done.load());
        throttler.set_limit_kbps(0);
        worker.join();
        CHECK(done.load());
    }

    // --- Cancellation aborts promptly -------------------------------------
    {
        dynacopy::BandwidthThrottler throttler(1);  // 1 KiB/s
        std::atomic<bool> cancel{false};
        std::atomic<bool> result{true};
        const Clock::time_point start = Clock::now();
        std::thread worker([&] {
            result.store(throttler.consume(8 * kMiB, [&cancel] {
                return cancel.load();
            }));
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        cancel.store(true);
        worker.join();
        CHECK(!result.load());
        CHECK(seconds_since(start) < 1.5);
    }

    // --- Reset restores the burst and clears accounting --------------------
    {
        dynacopy::BandwidthThrottler throttler(256);
        CHECK(throttler.consume(64 * kKiB));
        CHECK(throttler.bytes_consumed() >= 64 * kKiB);
        throttler.reset();
        CHECK_EQ(throttler.bytes_consumed(), 0);
    }

    // --- Coordinator integration ------------------------------------------
    const std::string root = dctest::make_temp_dir("throttle");
    REQUIRE(!root.empty());
    const std::string source = join(root, "source");
    dynacopy::Error mkdir_err;
    REQUIRE(dynacopy::pal::create_directories(source, mkdir_err));
    REQUIRE(dctest::make_file(join(source, "payload.bin"), 512 * kKiB, 7));

    // A speed limit slows a real copy down.
    {
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.speed_limit_kbps = 512;
        dynacopy::CopyCoordinator coordinator(options);
        CHECK_EQ(coordinator.speed_limit_kbps(), 512);
        CHECK(coordinator.throttler() != nullptr);
        dynacopy::CopyStats stats;
        const Clock::time_point start = Clock::now();
        CHECK(coordinator.copy_tree(source, join(root, "limited"), stats));
        const double elapsed = seconds_since(start);
        CHECK(elapsed >= 0.3);
        CHECK(elapsed < 8.0);
        CHECK_EQ(stats.files_copied, 1);
        CHECK_EQ(stats.bytes_copied, 512 * kKiB);
    }

    // Raising the limit live finishes a throttled copy quickly.
    {
        REQUIRE(dctest::make_file(join(source, "big.bin"), 4 * kMiB, 9));
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.speed_limit_kbps = 32;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        std::atomic<bool> ok{false};
        std::thread worker([&] {
            ok.store(coordinator.copy_tree(source, join(root, "unthrottled"), stats));
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        const Clock::time_point start = Clock::now();
        coordinator.set_speed_limit_kbps(0);
        worker.join();
        CHECK(ok.load());
        CHECK(seconds_since(start) < 5.0);
        CHECK_EQ(stats.files_copied, 2);
    }

    // Cancelling a throttled copy does not hang in the token bucket.
    {
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.speed_limit_kbps = 32;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        std::atomic<bool> ok{true};
        std::thread worker([&] {
            ok.store(coordinator.copy_tree(source, join(root, "cancelled"), stats));
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        const Clock::time_point start = Clock::now();
        coordinator.cancel();
        worker.join();
        CHECK(!ok.load());
        CHECK(stats.cancelled);
        CHECK(seconds_since(start) < 2.0);
    }

    dctest::remove_tree(root);
    TEST_END("test_throttle");
}
