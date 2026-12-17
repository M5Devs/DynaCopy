// DynaCopy - multi-source batch and GUI launch argument tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "dynacopy/coordinator.h"
#include "dynacopy/gui_model.h"
#include "dynacopy/platform.h"
#include "test_support.h"

namespace {

std::string join(const std::string& root, const std::string& child) {
    return dynacopy::pal::path_join(root, child);
}

bool make_dirs(const std::string& path) {
    dynacopy::Error error;
    return dynacopy::pal::create_directories(path, error);
}

}  // namespace

int main() {
    TEST_BEGIN("test_batch");

    const std::string root = dctest::make_temp_dir("batch");
    REQUIRE(!root.empty());
    const std::string source_a = join(root, "source_a");
    const std::string source_b = join(root, "source_b");
    const std::string source_file = join(root, "loose.txt");
    const std::string destination = join(root, "destination");
    REQUIRE(make_dirs(join(source_a, "nested")));
    REQUIRE(make_dirs(source_b));
    REQUIRE(dctest::write_file(join(source_a, "a.txt"), "alpha"));
    REQUIRE(dctest::write_file(join(source_a, "nested/a2.txt"), "alpha2"));
    REQUIRE(dctest::write_file(join(source_b, "b.txt"), "beta"));
    REQUIRE(dctest::write_file(source_file, "loose"));

    dynacopy::CopyOptions options;
    options.threads = 2;
    options.verify = true;
    dynacopy::CopyCoordinator coordinator(options);
    dynacopy::CopyStats stats;
    const std::vector<std::string> sources = {source_a, source_b, source_file};
    CHECK(coordinator.copy_paths(sources, destination, stats));
    CHECK_EQ(stats.files_copied, 4);
    CHECK_EQ(stats.files_failed, 0);
    CHECK_EQ(stats.files_verified, 4);
    CHECK_STR(dctest::read_file(join(destination, "source_a/a.txt")), "alpha");
    CHECK_STR(dctest::read_file(join(destination, "source_a/nested/a2.txt")),
              "alpha2");
    CHECK_STR(dctest::read_file(join(destination, "source_b/b.txt")), "beta");
    CHECK_STR(dctest::read_file(join(destination, "loose.txt")), "loose");
    CHECK(coordinator.state() == dynacopy::CopyState::Completed);

    // Single-file copy_tree is useful to launchers and is covered separately.
    const std::string single_destination = join(root, "single");
    dynacopy::CopyStats single_stats;
    CHECK(coordinator.copy_tree(source_file, single_destination, single_stats));
    CHECK_EQ(single_stats.files_copied, 1);
    CHECK_STR(dctest::read_file(single_destination), "loose");

    // GUI controller uses the same batch path for multi-selection launches.
    const std::string gui_destination = join(root, "gui_destination");
    dynacopy::GuiController controller;
    controller.view_model().settings().sources = {source_a, source_b, source_file};
    controller.view_model().settings().destination = gui_destination;
    controller.view_model().settings().threads = 2;
    controller.view_model().settings().verify = true;
    REQUIRE(controller.start());
    for (int i = 0; i < 500; ++i) {
        controller.update();
        const dynacopy::CopyState state = controller.view_model().state();
        if (state == dynacopy::CopyState::Completed ||
            state == dynacopy::CopyState::Failed ||
            state == dynacopy::CopyState::Cancelled) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    controller.update();
    CHECK(controller.view_model().state() == dynacopy::CopyState::Completed);
    CHECK_EQ(controller.view_model().stats().files_copied, 4);
    CHECK_STR(dctest::read_file(join(gui_destination, "source_a/a.txt")), "alpha");
    CHECK_STR(dctest::read_file(join(gui_destination, "source_b/b.txt")), "beta");
    CHECK_STR(dctest::read_file(join(gui_destination, "loose.txt")), "loose");

    // Move batch removes only successfully moved sources.
    const std::string move_destination = join(root, "moved");
    dynacopy::CopyOptions move_options;
    move_options.threads = 2;
    move_options.move = true;
    dynacopy::CopyCoordinator mover(move_options);
    dynacopy::CopyStats move_stats;
    CHECK(mover.copy_paths({source_a, source_file}, move_destination, move_stats));
    CHECK_EQ(move_stats.files_copied, 3);
    CHECK(!dynacopy::pal::path_exists(source_a));
    CHECK(!dynacopy::pal::path_exists(source_file));
    CHECK(dynacopy::pal::path_exists(join(move_destination, "source_a/a.txt")));
    CHECK(dynacopy::pal::path_exists(join(move_destination, "loose.txt")));

    // GUI launch grammar.
    const dynacopy::GuiLaunchOptions explicit_options =
        dynacopy::parse_launch_args(std::vector<std::string>{
            "--mode", "move", "--auto-start", "--src", "/tmp/one", "/tmp/two",
            "--dst", "/tmp/dst"});
    CHECK(explicit_options.error.empty());
    CHECK(explicit_options.auto_start);
    CHECK(explicit_options.mode == dynacopy::TransferMode::Move);
    CHECK_EQ(explicit_options.sources.size(), 2);
    CHECK_STR(explicit_options.destination, "/tmp/dst");

    const dynacopy::GuiLaunchOptions positional =
        dynacopy::parse_launch_args(std::vector<std::string>{"/tmp/one", "/tmp/two"});
    CHECK_EQ(positional.sources.size(), 2);
    CHECK(!positional.auto_start);

    const dynacopy::GuiLaunchOptions bad =
        dynacopy::parse_launch_args(std::vector<std::string>{"--mode", "bogus"});
    CHECK(!bad.error.empty());

    dynacopy::TransferViewModel model;
    model.settings().sources = {"/tmp/one", "/tmp/two"};
    model.settings().destination = "/tmp/dst";
    CHECK(model.can_start());
    model.settings().sources.clear();
    CHECK(!model.can_start());

    dctest::remove_tree(root);
    CHECK(!dynacopy::pal::path_exists(root));
    TEST_END("test_batch");
}
