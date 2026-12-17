// Pause / resume / cancel and progress reporting during an active copy.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "dynacopy/coordinator.h"
#include "dynacopy/platform.h"
#include "test_support.h"

using dynacopy::CopyCoordinator;
using dynacopy::CopyOptions;
using dynacopy::CopyState;
using dynacopy::CopyStats;
using dynacopy::Error;
using dynacopy::ProgressSnapshot;
namespace pal = dynacopy::pal;

namespace {

bool build_tree(const std::string& root, int files, std::uint64_t size,
                std::uint64_t seed_base) {
    Error err;
    if (!pal::create_directories(pal::path_join(root, "nested"), err)) {
        return false;
    }
    for (int i = 0; i < files; ++i) {
        const std::string directory =
            (i % 2 == 0) ? root : pal::path_join(root, "nested");
        const std::string path =
            pal::path_join(directory, "f" + std::to_string(i) + ".bin");
        if (!dctest::make_file(path, size, seed_base + static_cast<std::uint64_t>(i))) {
            return false;
        }
    }
    return true;
}

bool wait_for_state(CopyCoordinator& coordinator, CopyState state, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (coordinator.state() == state) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return coordinator.state() == state;
}

}  // namespace

int main() {
    TEST_BEGIN("control");

    const std::string base = dctest::make_temp_dir("control");
    REQUIRE(!base.empty());
    const std::string src = pal::path_join(base, "src");
    REQUIRE(build_tree(src, 12, 1ULL * 1024 * 1024, 10));

    CopyOptions options;
    options.threads = 2;
    options.buffer_size = 64 * 1024;

    // Cancel before the copy starts must be honoured, not reset by copy_tree.
    {
        const std::string dst = pal::path_join(base, "cancelled_before_start");
        CopyCoordinator coordinator(options);
        coordinator.cancel();

        CopyStats stats;
        CHECK(!coordinator.copy_tree(src, dst, stats));
        CHECK(stats.cancelled);
        CHECK(coordinator.cancelled());
        CHECK(coordinator.state() == CopyState::Cancelled);
        CHECK(!pal::path_exists(dst));
    }

    // Pause before the copy starts: workers must block before any byte moves.
    {
        const std::string dst = pal::path_join(base, "paused_then_resumed");
        CopyCoordinator coordinator(options);
        coordinator.pause();

        CopyStats stats;
        bool ok = false;
        std::thread worker([&] { ok = coordinator.copy_tree(src, dst, stats); });

        CHECK(wait_for_state(coordinator, CopyState::Paused, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const ProgressSnapshot paused = coordinator.progress();
        CHECK(paused.state == CopyState::Paused);
        CHECK_EQ(paused.bytes_copied, 0);
        CHECK_EQ(paused.active_workers, 0);
        CHECK_EQ(paused.files_copied, 0);

        coordinator.resume();
        worker.join();

        CHECK(ok);
        CHECK_EQ(stats.files_copied, 12);
        CHECK_EQ(stats.files_failed, 0);
        CHECK_EQ(stats.bytes_copied, 12ULL * 1024 * 1024);
        CHECK(coordinator.state() == CopyState::Completed);
        const ProgressSnapshot done = coordinator.progress();
        CHECK(done.state == CopyState::Completed);
        CHECK_EQ(done.bytes_copied, stats.bytes_copied);

        std::string message;
        CHECK(dctest::verify_trees_equal(src, dst, true, message));
        if (!message.empty()) {
            std::fprintf(stderr, "  tree mismatch: %s\n", message.c_str());
        }
    }

    // Cancel while paused: the scan loop and any blocked workers must wake.
    {
        const std::string dst = pal::path_join(base, "cancelled_while_paused");
        CopyCoordinator coordinator(options);
        coordinator.pause();

        CopyStats stats;
        bool ok = true;
        std::thread worker([&] { ok = coordinator.copy_tree(src, dst, stats); });

        CHECK(wait_for_state(coordinator, CopyState::Paused, 3000));
        coordinator.cancel();
        worker.join();

        CHECK(!ok);
        CHECK(stats.cancelled);
        CHECK(coordinator.cancelled());
        CHECK(coordinator.state() == CopyState::Cancelled);
    }

    // Progress callback is invoked at least once and sees the final state.
    {
        const std::string dst = pal::path_join(base, "with_progress");
        CopyCoordinator coordinator(options);
        std::atomic<int> calls{0};
        std::atomic<int> completed{0};
        coordinator.set_progress_callback([&](const ProgressSnapshot& snapshot) {
            calls.fetch_add(1);
            if (snapshot.state == CopyState::Completed) {
                completed.fetch_add(1);
            }
        });

        CopyStats stats;
        CHECK(coordinator.copy_tree(src, dst, stats));
        CHECK(calls.load() >= 1);
        CHECK(completed.load() >= 1);
    }

    // Cancel during an active copy (best effort on very fast storage).
    {
        const std::string big_src = pal::path_join(base, "bigsrc");
        Error err;
        REQUIRE(pal::create_directory(big_src, err));
        REQUIRE(dctest::make_file(pal::path_join(big_src, "big.bin"),
                                  64ULL * 1024 * 1024, 99));

        CopyOptions active_options = options;
        active_options.threads = 1;
        active_options.buffer_size = 4096;

        const std::string dst = pal::path_join(base, "cancelled_active");
        CopyCoordinator coordinator(active_options);
        CopyStats stats;
        bool ok = true;
        std::thread worker([&] { ok = coordinator.copy_tree(big_src, dst, stats); });

        bool saw_progress = false;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            const ProgressSnapshot snapshot = coordinator.progress();
            if (snapshot.bytes_copied > 0) {
                saw_progress = true;
                break;
            }
            if (coordinator.state() == CopyState::Completed ||
                coordinator.state() == CopyState::Failed) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (saw_progress) {
            coordinator.cancel();
        }
        worker.join();

        if (saw_progress) {
            CHECK(!ok);
            CHECK(stats.cancelled);
            CHECK(coordinator.state() == CopyState::Cancelled);
        } else {
            CHECK(ok);
            CHECK(coordinator.state() == CopyState::Completed);
        }
    }

    dctest::remove_tree(base);
    CHECK(!pal::path_exists(base));

    TEST_END("control");
}
