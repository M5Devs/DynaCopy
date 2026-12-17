// DynaCopy - headless tests for the GUI transfer model/controller.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>
#include <cmath>
#include <string>
#include <thread>

#include "dynacopy/gui_model.h"
#include "test_support.h"

int main() {
    TEST_BEGIN("test_view_model");

    dynacopy::TransferViewModel model;
    CHECK(model.state() == dynacopy::CopyState::Idle);
    CHECK(!model.can_start());

    model.settings().source = "/tmp/source";
    model.settings().destination = "/tmp/destination";
    CHECK(model.can_start());

    model.settings().mode = dynacopy::TransferMode::Mirror;
    model.settings().verify = true;
    model.settings().no_overwrite = true;
    model.settings().dry_run = true;
    model.settings().threads = 4;
    model.settings().retries = 7;
    model.settings().excludes = "*.tmp, node_modules/\n build/";
    dynacopy::CopyOptions options = model.to_copy_options();
    CHECK(options.mirror);
    CHECK(options.sync);
    CHECK(options.verify);
    CHECK(options.dry_run);
    CHECK(!options.overwrite);
    CHECK_EQ(options.threads, 4);
    CHECK_EQ(options.retries, 7);
    CHECK_EQ(options.excludes.size(), 3);
    CHECK_STR(options.excludes[0], "*.tmp");
    CHECK_STR(options.excludes[1], "node_modules/");
    CHECK_STR(options.excludes[2], "build/");

    model.settings().mode = dynacopy::TransferMode::Sync;
    options = model.to_copy_options();
    CHECK(options.sync);
    CHECK(!options.mirror);
    CHECK(!options.move);

    model.settings().mode = dynacopy::TransferMode::Move;
    options = model.to_copy_options();
    CHECK(options.move);
    CHECK(!options.sync);

    model.settings().mode = dynacopy::TransferMode::Copy;
    options = model.to_copy_options();
    CHECK(!options.sync);
    CHECK(!options.mirror);
    CHECK(!options.move);

    // Rolling 60-second speed history is capped at 60 samples.
    for (int i = 0; i < 100; ++i) {
        model.record_speed_sample(static_cast<double>(i) * 0.5,
                                  static_cast<double>(i));
    }
    CHECK_EQ(model.speed_history().size(), dynacopy::TransferViewModel::kMaxSpeedSamples);
    CHECK_EQ(model.speed_history().front().timestamp, 20.0);
    CHECK_EQ(model.speed_history().back().timestamp, 49.5);
    CHECK_EQ(model.current_speed_mib(), 99.0);

    // ETA and overall progress use copied + skipped bytes.
    model.begin();
    dynacopy::ProgressSnapshot progress;
    progress.state = dynacopy::CopyState::Running;
    progress.total_bytes = 100ULL * 1024 * 1024;
    progress.bytes_copied = 20ULL * 1024 * 1024;
    progress.bytes_per_second = 10.0 * 1024 * 1024;
    model.apply_progress(progress, 100.0);
    CHECK(model.state() == dynacopy::CopyState::Running);
    CHECK(std::fabs(model.progress_fraction() - 0.2) < 1e-9);
    CHECK(std::fabs(model.eta_seconds() - 8.0) < 1e-6);
    CHECK(std::fabs(model.current_speed_mib() - 10.0) < 1e-6);

    progress.bytes_skipped = 20ULL * 1024 * 1024;
    model.apply_progress(progress, 101.0);
    CHECK(std::fabs(model.progress_fraction() - 0.4) < 1e-9);
    CHECK(std::fabs(model.eta_seconds() - 6.0) < 1e-6);

    // State transitions.
    model.begin();
    CHECK(model.state() == dynacopy::CopyState::Running);
    model.pause();
    CHECK(model.state() == dynacopy::CopyState::Paused);
    model.resume();
    CHECK(model.state() == dynacopy::CopyState::Running);
    model.finish(true);
    CHECK(model.state() == dynacopy::CopyState::Completed);
    model.begin();
    model.finish(false, true);
    CHECK(model.state() == dynacopy::CopyState::Cancelled);
    model.begin();
    model.fail();
    CHECK(model.state() == dynacopy::CopyState::Failed);

    // Log truncation keeps the newest entries.
    model.clear_logs();
    for (int i = 0; i < 2000; ++i) {
        model.add_log(dynacopy::LogLevel::Info, "log " + std::to_string(i));
    }
    CHECK_EQ(model.logs().size(), dynacopy::TransferViewModel::kMaxLogEntries);
    CHECK_STR(model.logs().front().message, "log 1000");
    CHECK_STR(model.logs().back().message, "log 1999");

    CHECK_STR(dynacopy::TransferViewModel::format_bytes(0), "0 B");
    CHECK_STR(dynacopy::TransferViewModel::format_bytes(1024), "1.0 KiB");
    CHECK_STR(dynacopy::TransferViewModel::format_duration(65), "00:01:05");
    CHECK_STR(dynacopy::TransferViewModel::format_eta(0), "--:--:--");
    CHECK_STR(dynacopy::TransferViewModel::format_speed(2.5), "2.5 MiB/s");

    // Headless controller integration: worker thread -> view model.
    const std::string root = dctest::make_temp_dir("viewmodel");
    REQUIRE(!root.empty());
    const std::string source = dynacopy::pal::path_join(root, "source");
    const std::string destination = dynacopy::pal::path_join(root, "destination");
    dynacopy::Error mkdir_err;
    REQUIRE(dynacopy::pal::create_directories(source, mkdir_err));
    REQUIRE(dctest::write_file(dynacopy::pal::path_join(source, "hello.txt"),
                               "hello gui model"));

    dynacopy::GuiController controller;
    controller.view_model().settings().source = source;
    controller.view_model().settings().destination = destination;
    controller.view_model().settings().threads = 1;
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
    CHECK_EQ(controller.view_model().stats().files_copied, 1);
    CHECK_EQ(controller.view_model().stats().files_verified, 1);
    bool saw_copied = false;
    bool saw_verified = false;
    for (const dynacopy::LogEntry& entry : controller.view_model().logs()) {
        if (entry.message.find("Copied:") == 0) {
            saw_copied = true;
        }
        if (entry.message.find("Verified:") == 0) {
            saw_verified = true;
        }
    }
    CHECK(saw_copied);
    CHECK(saw_verified);
    CHECK_STR(dctest::read_file(dynacopy::pal::path_join(destination, "hello.txt")),
              "hello gui model");

    dctest::remove_tree(root);
    TEST_END("test_view_model");
}
