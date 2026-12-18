// DynaCopy - M7 collision policy, rename and interactive-resolver tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "dynacopy/collision.h"
#include "dynacopy/coordinator.h"
#include "dynacopy/platform.h"
#include "test_support.h"

namespace {

std::string join(const std::string& root, const std::string& child) {
    return dynacopy::pal::path_join(root, child);
}

bool make_dirs(const std::string& path) {
    dynacopy::Error err;
    return dynacopy::pal::create_directories(path, err);
}

bool exists(const std::string& path) { return dynacopy::pal::path_exists(path); }

std::string read(const std::string& path) { return dctest::read_file(path); }

/// Builds source/destination trees where every file exists on both sides.
void prepare_pair(const std::string& root, const std::string& name,
                  std::vector<std::string>& files) {
    const std::string source = join(root, name + "_src");
    const std::string destination = join(root, name + "_dst");
    CHECK(make_dirs(source));
    CHECK(make_dirs(destination));
    for (const std::string& file : files) {
        CHECK(dctest::write_file(join(source, file), "source-" + file));
        CHECK(dctest::set_mtime(join(source, file), 2000));
        CHECK(dctest::write_file(join(destination, file), "destination-" + file));
        CHECK(dctest::set_mtime(join(destination, file), 1000));
    }
}

}  // namespace

int main() {
    TEST_BEGIN("test_collision");

    // --- Rename naming -----------------------------------------------------
    // Compare file names rather than whole paths: the PAL normalises
    // separators, so "a/file.txt" becomes "a\\file.txt" on Windows.
    const std::string base = dynacopy::pal::path_join("a", "file.txt");
    const auto renamed = [](const std::string& path) {
        return dynacopy::pal::path_filename(path);
    };
    CHECK_STR(renamed(dynacopy::collision_rename_path(base, 1)), "file (1).txt");
    CHECK_STR(renamed(dynacopy::collision_rename_path(base, 3)), "file (3).txt");
    CHECK_STR(renamed(dynacopy::collision_rename_path(
                  dynacopy::pal::path_join("a", "archive.tar.gz"), 2)),
              "archive.tar (2).gz");
    CHECK_STR(renamed(dynacopy::collision_rename_path(
                  dynacopy::pal::path_join("a", ".bashrc"), 1)),
              ".bashrc (1)");
    CHECK_STR(renamed(dynacopy::collision_rename_path(
                  dynacopy::pal::path_join("a", "noext"), 1)),
              "noext (1)");
    CHECK_STR(dynacopy::collision_rename_path(base, 0), base);
    CHECK_STR(dynacopy::pal::path_parent(dynacopy::collision_rename_path(base, 1)),
              dynacopy::pal::path_parent(base));
#if defined(_WIN32)
    CHECK_STR(dynacopy::collision_rename_path("C:\\a\\file.txt", 1),
              "C:\\a\\file (1).txt");
#endif

    // --- Policy parsing ----------------------------------------------------
    dynacopy::CollisionPolicy policy = dynacopy::CollisionPolicy::Ask;
    CHECK(dynacopy::parse_collision_policy("overwrite", policy));
    CHECK(policy == dynacopy::CollisionPolicy::Overwrite);
    CHECK(dynacopy::parse_collision_policy("skip", policy));
    CHECK(policy == dynacopy::CollisionPolicy::Skip);
    CHECK(dynacopy::parse_collision_policy("newer", policy));
    CHECK(policy == dynacopy::CollisionPolicy::OverwriteIfNewer);
    CHECK(dynacopy::parse_collision_policy("rename", policy));
    CHECK(policy == dynacopy::CollisionPolicy::Rename);
    CHECK(dynacopy::parse_collision_policy("cancel", policy));
    CHECK(policy == dynacopy::CollisionPolicy::Cancel);

    // --- Resolver basics ---------------------------------------------------
    const std::string root = dctest::make_temp_dir("collision");
    REQUIRE(!root.empty());
    const std::string existing = join(root, "existing.txt");
    REQUIRE(dctest::write_file(existing, "old"));
    REQUIRE(dctest::set_mtime(existing, 500));

    dynacopy::CollisionInfo info;
    info.source = join(root, "source.txt");
    info.destination = existing;
    info.source_size = 10;
    info.destination_size = 3;
    info.source_mtime_sec = 1000;
    info.destination_mtime_sec = 500;
    CHECK(!info.destination_is_newer());
    info.destination_mtime_sec = 1500;
    CHECK(info.destination_is_newer());

    {
        dynacopy::CollisionResolver resolver(dynacopy::CollisionPolicy::Overwrite);
        CHECK(resolver.resolve(info).decision == dynacopy::CollisionDecision::Overwrite);
        resolver.set_policy(dynacopy::CollisionPolicy::Skip);
        CHECK(resolver.resolve(info).decision == dynacopy::CollisionDecision::Skip);
        resolver.set_policy(dynacopy::CollisionPolicy::Cancel);
        CHECK(resolver.resolve(info).decision == dynacopy::CollisionDecision::Cancel);
        resolver.set_policy(dynacopy::CollisionPolicy::OverwriteIfNewer);
        CHECK(resolver.resolve(info).decision ==
              dynacopy::CollisionDecision::OverwriteIfNewer);
    }
    {
        dynacopy::CollisionResolver resolver(dynacopy::CollisionPolicy::Rename);
        const dynacopy::CollisionResolution resolution = resolver.resolve(info);
        CHECK(resolution.decision == dynacopy::CollisionDecision::Rename);
        CHECK_STR(resolution.target, join(root, "existing (1).txt"));
        CHECK(!exists(resolution.target));
        // A second resolution picks the next free name.
        REQUIRE(dctest::write_file(join(root, "existing (1).txt"), "x"));
        const dynacopy::CollisionResolution second = resolver.resolve(info);
        CHECK_STR(second.target, join(root, "existing (2).txt"));
    }

    // Ask with "apply to all" invokes the callback exactly once.
    {
        std::atomic<int> calls{0};
        dynacopy::CollisionResolver resolver(
            dynacopy::CollisionPolicy::Ask,
            [&calls](const dynacopy::CollisionInfo&) {
                calls.fetch_add(1);
                return dynacopy::CollisionAnswer{dynacopy::CollisionDecision::Skip, true};
            });
        for (int i = 0; i < 5; ++i) {
            CHECK(resolver.resolve(info).decision == dynacopy::CollisionDecision::Skip);
        }
        CHECK_EQ(calls.load(), 1);
        CHECK(resolver.apply_to_all_active());
        resolver.clear_apply_to_all();
        CHECK(!resolver.apply_to_all_active());
        CHECK(resolver.resolve(info).decision == dynacopy::CollisionDecision::Skip);
        CHECK_EQ(calls.load(), 2);
    }

    // An Ask resolver without a callback defaults to Skip (never blocks).
    {
        dynacopy::CollisionResolver resolver(dynacopy::CollisionPolicy::Ask);
        CHECK(resolver.resolve(info).decision == dynacopy::CollisionDecision::Skip);
    }

    // --- Coordinator integration ------------------------------------------
    std::vector<std::string> files = {"a.txt"};

    // Overwrite.
    {
        prepare_pair(root, "overwrite", files);
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.collision = dynacopy::CollisionPolicy::Overwrite;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(join(root, "overwrite_src"),
                                    join(root, "overwrite_dst"), stats));
        CHECK_EQ(stats.files_copied, 1);
        CHECK_STR(read(join(root, "overwrite_dst/a.txt")), "source-a.txt");
    }

    // Skip.
    {
        prepare_pair(root, "skip", files);
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.collision = dynacopy::CollisionPolicy::Skip;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(join(root, "skip_src"), join(root, "skip_dst"),
                                    stats));
        CHECK_EQ(stats.files_copied, 0);
        CHECK_EQ(stats.files_skipped, 1);
        CHECK_STR(read(join(root, "skip_dst/a.txt")), "destination-a.txt");
    }

    // Rename.
    {
        prepare_pair(root, "rename", files);
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.collision = dynacopy::CollisionPolicy::Rename;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(join(root, "rename_src"),
                                    join(root, "rename_dst"), stats));
        CHECK_EQ(stats.files_copied, 1);
        CHECK_STR(read(join(root, "rename_dst/a.txt")), "destination-a.txt");
        CHECK_STR(read(join(root, "rename_dst/a (1).txt")), "source-a.txt");
    }

    // OverwriteIfNewer: newer destination is kept, older is replaced.
    {
        prepare_pair(root, "newer", files);
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.collision = dynacopy::CollisionPolicy::OverwriteIfNewer;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(join(root, "newer_src"), join(root, "newer_dst"),
                                    stats));
        CHECK_STR(read(join(root, "newer_dst/a.txt")), "source-a.txt");

        // Make the destination newer than the source and copy again.
        REQUIRE(dctest::write_file(join(root, "newer_dst/a.txt"), "keep-me"));
        REQUIRE(dctest::set_mtime(join(root, "newer_dst/a.txt"), 5000));
        dynacopy::CopyStats again;
        CHECK(coordinator.copy_tree(join(root, "newer_src"), join(root, "newer_dst"),
                                    again));
        CHECK_EQ(again.files_copied, 0);
        CHECK_EQ(again.files_skipped, 1);
        CHECK_STR(read(join(root, "newer_dst/a.txt")), "keep-me");
    }

    // Cancel aborts the transfer at the first conflict.
    {
        prepare_pair(root, "cancel", files);
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.collision = dynacopy::CollisionPolicy::Cancel;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(!coordinator.copy_tree(join(root, "cancel_src"),
                                     join(root, "cancel_dst"), stats));
        CHECK(stats.cancelled);
        CHECK(coordinator.state() == dynacopy::CopyState::Cancelled);
        CHECK_STR(read(join(root, "cancel_dst/a.txt")), "destination-a.txt");
    }

    // Ask + apply-to-all Skip.
    {
        std::vector<std::string> two = {"x.txt", "y.txt"};
        prepare_pair(root, "ask", two);
        std::atomic<int> calls{0};
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.collision = dynacopy::CollisionPolicy::Ask;
        options.collision_callback = [&calls](const dynacopy::CollisionInfo&) {
            calls.fetch_add(1);
            return dynacopy::CollisionAnswer{dynacopy::CollisionDecision::Skip, true};
        };
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(join(root, "ask_src"), join(root, "ask_dst"),
                                    stats));
        CHECK_EQ(calls.load(), 1);
        CHECK_EQ(stats.files_skipped, 2);
        CHECK_STR(read(join(root, "ask_dst/x.txt")), "destination-x.txt");
        CHECK_STR(read(join(root, "ask_dst/y.txt")), "destination-y.txt");
    }

    // Ask + apply-to-all Rename.
    {
        std::vector<std::string> two = {"x.txt", "y.txt"};
        prepare_pair(root, "askrename", two);
        std::atomic<int> calls{0};
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.collision = dynacopy::CollisionPolicy::Ask;
        options.collision_callback = [&calls](const dynacopy::CollisionInfo&) {
            calls.fetch_add(1);
            return dynacopy::CollisionAnswer{dynacopy::CollisionDecision::Rename, true};
        };
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(join(root, "askrename_src"),
                                    join(root, "askrename_dst"), stats));
        CHECK_EQ(calls.load(), 1);
        CHECK_EQ(stats.files_copied, 2);
        CHECK_STR(read(join(root, "askrename_dst/x (1).txt")), "source-x.txt");
        CHECK_STR(read(join(root, "askrename_dst/y (1).txt")), "source-y.txt");
    }

    dctest::remove_tree(root);
    TEST_END("test_collision");
}
