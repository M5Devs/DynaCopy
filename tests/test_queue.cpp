// DynaCopy - M7 live queue, prompts and GUI controller tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "dynacopy/config.h"
#include "dynacopy/coordinator.h"
#include "dynacopy/gui_model.h"
#include "dynacopy/platform.h"
#include "test_support.h"

namespace {

constexpr std::uint64_t kKiB = 1024;

std::string join(const std::string& root, const std::string& child) {
    return dynacopy::pal::path_join(root, child);
}

bool make_dirs(const std::string& path) {
    dynacopy::Error err;
    return dynacopy::pal::create_directories(path, err);
}

bool exists(const std::string& path) { return dynacopy::pal::path_exists(path); }

bool terminal(dynacopy::CopyState state) {
    return state == dynacopy::CopyState::Completed ||
           state == dynacopy::CopyState::Failed ||
           state == dynacopy::CopyState::Cancelled;
}

/// Pumps the controller until @p predicate holds or the timeout expires.
bool wait_for(dynacopy::GuiController& controller,
              const std::function<bool()>& predicate, int timeout_ms = 30000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    for (;;) {
        controller.update();
        if (predicate()) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

}  // namespace

int main() {
    TEST_BEGIN("test_queue");

    // --- TransferQueue model ----------------------------------------------
    {
        dynacopy::TransferQueue queue;
        queue.set_sources({"/a", "/b", "/a", ""});
        CHECK_EQ(queue.size(), 2);
        CHECK(!queue.add("/a"));
        CHECK(queue.add("/c"));
        CHECK_EQ(queue.size(), 3);
        CHECK(queue.copyable("/a"));
        CHECK(!queue.copyable("/missing"));

        CHECK(queue.skip_at(1));  // skip /b
        CHECK(!queue.copyable("/b"));
        CHECK_EQ(queue.pending_count(), 2);

        CHECK(queue.remove_at(0));  // drop /a
        CHECK_EQ(queue.size(), 2);
        CHECK_EQ(queue.pending_sources().size(), 1);

        CHECK(queue.remove_at(0));  // drop the skipped /b
        CHECK_EQ(queue.size(), 1);
        queue.mark_started({"/c"});
        CHECK_EQ(queue.pending_count(), 0);
        CHECK(!queue.remove_at(0));  // started rows are immutable
        queue.reset_started();
        CHECK_EQ(queue.pending_count(), 1);
        queue.clear();
        CHECK_EQ(queue.size(), 0);
    }

    // --- Config <-> GUI settings mapping ----------------------------------
    {
        dynacopy::GuiSettings settings;
        settings.profile = dynacopy::HardwareProfile::LegacyHDD;
        settings.threads = 2;
        settings.verify = true;
        settings.preserve_times = false;
        settings.collision = dynacopy::CollisionPolicy::Rename;
        settings.speed_limit_kbps = 2048;
        settings.skip_space_check = true;
        settings.integration_enabled = true;
        settings.intercept_paste = true;

        const dynacopy::Config config = dynacopy::gui_settings_to_config(settings);
        CHECK(config.profile == dynacopy::HardwareProfile::LegacyHDD);
        CHECK_EQ(config.threads, 2);
        CHECK(config.verify);
        CHECK(!config.preserve_timestamps);
        CHECK(config.collision == dynacopy::CollisionPolicy::Rename);
        CHECK_EQ(config.speed_limit_kbps, 2048);
        CHECK(config.skip_space_check);
        CHECK(config.integration_enabled);
        CHECK(config.intercept_paste);

        dynacopy::GuiSettings restored;
        dynacopy::apply_config_to_gui_settings(config, restored);
        CHECK(restored.profile == settings.profile);
        CHECK_EQ(restored.threads, settings.threads);
        CHECK(restored.verify);
        CHECK(!restored.preserve_times);
        CHECK(restored.collision == settings.collision);
        CHECK_EQ(restored.speed_limit_kbps, settings.speed_limit_kbps);
        CHECK(restored.skip_space_check);

        // Profile defaults feed the engine when the user leaves threads at 0.
        dynacopy::TransferViewModel profiled;
        profiled.settings().profile = dynacopy::HardwareProfile::BalancedSSD;
        profiled.settings().threads = 0;
        const dynacopy::CopyOptions options = profiled.to_copy_options();
        CHECK_EQ(options.threads, dynacopy::profile_defaults(profiled.settings().profile).threads);
        CHECK(options.buffer_size >= 1u << 20);
    }

    const std::string root = dctest::make_temp_dir("queue");
    REQUIRE(!root.empty());

    // --- Coordinator source gate ------------------------------------------
    {
        const std::string a = join(root, "gate_a");
        const std::string b = join(root, "gate_b");
        const std::string c = join(root, "gate_c");
        REQUIRE(make_dirs(a));
        REQUIRE(make_dirs(b));
        REQUIRE(make_dirs(c));
        REQUIRE(dctest::write_file(join(a, "a.txt"), "a"));
        REQUIRE(dctest::write_file(join(b, "b.txt"), "b"));
        REQUIRE(dctest::write_file(join(c, "c.txt"), "c"));

        dynacopy::CopyOptions options;
        options.threads = 1;
        options.source_gate = [&b](const std::string& source) { return source != b; };
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        const std::string destination = join(root, "gate_dst");
        CHECK(coordinator.copy_paths({a, b, c}, destination, stats));
        CHECK_EQ(stats.files_copied, 2);
        CHECK_EQ(stats.files_skipped, 1);
        CHECK(exists(join(destination, "gate_a/a.txt")));
        CHECK(exists(join(destination, "gate_c/c.txt")));
        CHECK(!exists(join(destination, "gate_b")));
    }

    // --- Controller: queue items added mid-transfer are copied ------------
    {
        const std::string source_a = join(root, "chain_a");
        const std::string source_b = join(root, "chain_b");
        const std::string destination = join(root, "chain_dst");
        REQUIRE(make_dirs(source_a));
        REQUIRE(make_dirs(source_b));
        REQUIRE(dctest::make_file(join(source_a, "a.bin"), 256 * kKiB, 3));
        REQUIRE(dctest::write_file(join(source_b, "b.txt"), "b"));

        dynacopy::GuiController controller;
        controller.view_model().settings().sources = {source_a};
        controller.view_model().settings().destination = destination;
        controller.view_model().settings().threads = 1;
        controller.view_model().settings().speed_limit_kbps = 256;
        REQUIRE(controller.start());
        CHECK_EQ(controller.queue().size(), 1);
        CHECK(wait_for(controller, [&controller] {
            const std::vector<dynacopy::QueuedItem> items = controller.queue().items();
            return !items.empty() && items.front().started;
        }, 10000));

        CHECK(controller.enqueue(source_b));
        CHECK_EQ(controller.queue().pending_count(), 1);
        CHECK(wait_for(controller, [&] {
            return exists(join(destination, "chain_b/b.txt"));
        }));
        CHECK(exists(join(destination, "chain_a/a.bin")));
        CHECK_EQ(controller.queue().pending_count(), 0);
    }

    // --- Controller: pending rows can be removed mid-transfer -------------
    {
        const std::string source_c = join(root, "drop_c");
        const std::string source_d = join(root, "drop_d");
        const std::string destination = join(root, "drop_dst");
        REQUIRE(make_dirs(source_c));
        REQUIRE(make_dirs(source_d));
        REQUIRE(dctest::make_file(join(source_c, "c.bin"), 256 * kKiB, 4));
        REQUIRE(dctest::write_file(join(source_d, "d.txt"), "d"));

        dynacopy::GuiController controller;
        controller.view_model().settings().sources = {source_c, source_d};
        controller.view_model().settings().destination = destination;
        controller.view_model().settings().threads = 1;
        controller.view_model().settings().speed_limit_kbps = 256;
        REQUIRE(controller.start());
        CHECK(wait_for(controller, [&controller] {
            const std::vector<dynacopy::QueuedItem> items = controller.queue().items();
            return items.size() == 2 && items[0].started && !items[1].started;
        }, 10000));
        CHECK(controller.remove_queued(1));
        CHECK(wait_for(controller, [&] {
            return terminal(controller.view_model().state()) && !controller.running();
        }));
        CHECK(exists(join(destination, "drop_c/c.bin")));
        CHECK(!exists(join(destination, "drop_d")));
    }

    // --- Controller: File Exists dialog (Ask) -----------------------------
    {
        const std::string source_file = join(root, "dialog_src.txt");
        const std::string destination = join(root, "dialog_dst");
        REQUIRE(dctest::write_file(source_file, "new-content"));
        REQUIRE(make_dirs(destination));
        REQUIRE(dctest::write_file(join(destination, "dialog_src.txt"), "old"));

        dynacopy::GuiController controller;
        controller.view_model().settings().source = source_file;
        controller.view_model().settings().destination = destination;
        controller.view_model().settings().threads = 1;
        controller.view_model().settings().collision = dynacopy::CollisionPolicy::Ask;
        REQUIRE(controller.start());

        CHECK(wait_for(controller, [&controller] {
            return controller.collision_prompt().active;
        }, 10000));
        const dynacopy::GuiController::CollisionPrompt prompt =
            controller.collision_prompt();
        CHECK_STR(prompt.info.destination, join(destination, "dialog_src.txt"));
        CHECK_EQ(prompt.info.destination_size, 3);
        controller.answer_collision(dynacopy::CollisionDecision::Overwrite, true);
        CHECK(wait_for(controller, [&] {
            return terminal(controller.view_model().state()) && !controller.running();
        }));
        CHECK_STR(dctest::read_file(join(destination, "dialog_src.txt")), "new-content");
    }

    // --- Controller: Insufficient Disk Space dialog -----------------------
    {
        const std::string source_file = join(root, "space_src.bin");
        const std::string destination = join(root, "space_dst");
        REQUIRE(dctest::make_file(source_file, 4096, 5));
        REQUIRE(make_dirs(destination));

        dynacopy::GuiController controller;
        controller.view_model().settings().source = source_file;
        controller.view_model().settings().destination = destination;
        controller.view_model().settings().threads = 1;
        controller.view_model().settings().available_bytes_override = 1;
        REQUIRE(controller.start());

        CHECK(wait_for(controller, [&controller] {
            return controller.disk_space_prompt().active;
        }, 10000));
        const dynacopy::GuiController::DiskSpacePrompt prompt =
            controller.disk_space_prompt();
        CHECK_EQ(prompt.info.required_bytes, 4096);
        CHECK_EQ(prompt.info.available_bytes, 1);
        CHECK(!prompt.info.sufficient);
        controller.answer_disk_space(true);
        CHECK(wait_for(controller, [&] {
            return exists(join(destination, "space_src.bin"));
        }));
    }

    // --- Controller: live speed limit change ------------------------------
    {
        const std::string source_file = join(root, "slow_src.bin");
        const std::string destination = join(root, "slow_dst");
        REQUIRE(dctest::make_file(source_file, 512 * kKiB, 6));
        REQUIRE(make_dirs(destination));

        dynacopy::GuiController controller;
        controller.view_model().settings().source = source_file;
        controller.view_model().settings().destination = destination;
        controller.view_model().settings().threads = 1;
        controller.view_model().settings().speed_limit_kbps = 32;
        REQUIRE(controller.start());
        CHECK(wait_for(controller, [&] {
            return controller.running() && controller.speed_limit_kbps() == 32;
        }, 10000));
        const auto start = std::chrono::steady_clock::now();
        controller.set_speed_limit_kbps(0);
        CHECK_EQ(controller.speed_limit_kbps(), 0);
        CHECK(wait_for(controller, [&] {
            return exists(join(destination, "slow_src.bin"));
        }));
        const double elapsed = std::chrono::duration<double>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
        CHECK(elapsed < 5.0);
    }

    dctest::remove_tree(root);
    TEST_END("test_queue");
}
