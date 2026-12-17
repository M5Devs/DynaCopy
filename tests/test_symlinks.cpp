// Symlink policy tests: Skip, CopyLink (preserve) and Dereference (follow).
// SPDX-License-Identifier: GPL-3.0-or-later

#include <string>

#include "dynacopy/coordinator.h"
#include "dynacopy/platform.h"
#include "test_support.h"

using dynacopy::CopyCoordinator;
using dynacopy::CopyOptions;
using dynacopy::CopyState;
using dynacopy::CopyStats;
using dynacopy::DirEntry;
using dynacopy::Error;
using dynacopy::FileType;
using dynacopy::SymlinkPolicy;
namespace pal = dynacopy::pal;

int main() {
    TEST_BEGIN("symlinks");

    const std::string base = dctest::make_temp_dir("symlinks");
    REQUIRE(!base.empty());
    const std::string src = pal::path_join(base, "src");
    Error err;
    REQUIRE(pal::create_directories(pal::path_join(src, "sub"), err));
    REQUIRE(dctest::write_file(pal::path_join(src, "file.txt"), "hello"));
    REQUIRE(dctest::write_file(pal::path_join(src, "sub/inner.txt"), "inner"));

    if (!dctest::make_symlink("file.txt", pal::path_join(src, "link.txt")) ||
        !dctest::make_symlink("sub", pal::path_join(src, "dirlink"))) {
        std::printf("  symlink creation unavailable on this platform; skipping\n");
        dctest::remove_tree(base);
        TEST_END("symlinks");
    }

    CopyOptions options;
    options.threads = 2;

    // CopyLink: both links are recreated with the same raw targets.
    {
        CopyOptions link_options = options;
        link_options.symlinks = SymlinkPolicy::CopyLink;
        const std::string dst = pal::path_join(base, "dst_link");
        CopyCoordinator coordinator(link_options);
        CopyStats stats;
        CHECK(coordinator.copy_tree(src, dst, stats));
        CHECK_EQ(stats.files_copied, 2);
        CHECK_EQ(stats.symlinks_copied, 2);
        CHECK_EQ(stats.symlinks_skipped, 0);

        std::string target;
        Error link_err;
        CHECK(pal::read_symlink(pal::path_join(dst, "link.txt"), target, link_err));
        CHECK_STR(target, "file.txt");
        link_err.clear();
        CHECK(pal::read_symlink(pal::path_join(dst, "dirlink"), target, link_err));
        CHECK_STR(target, "sub");
        CHECK_STR(dctest::read_file(pal::path_join(dst, "link.txt")), "hello");
        CHECK_STR(dctest::read_file(pal::path_join(dst, "dirlink/inner.txt")), "inner");
    }

    // Skip: links are reported but not created.
    {
        CopyOptions skip_options = options;
        skip_options.symlinks = SymlinkPolicy::Skip;
        const std::string dst = pal::path_join(base, "dst_skip");
        CopyCoordinator coordinator(skip_options);
        CopyStats stats;
        CHECK(coordinator.copy_tree(src, dst, stats));
        CHECK_EQ(stats.files_copied, 2);
        CHECK_EQ(stats.symlinks_copied, 0);
        CHECK_EQ(stats.symlinks_skipped, 2);
        CHECK(!pal::path_exists(pal::path_join(dst, "link.txt")));
        CHECK(!pal::path_exists(pal::path_join(dst, "dirlink")));
    }

    // Dereference: link targets are copied as real files and directories.
    {
        CopyOptions follow_options = options;
        follow_options.symlinks = SymlinkPolicy::Dereference;
        const std::string dst = pal::path_join(base, "dst_follow");
        CopyCoordinator coordinator(follow_options);
        CopyStats stats;
        CHECK(coordinator.copy_tree(src, dst, stats));
        CHECK_EQ(stats.files_copied, 4);
        CHECK_EQ(stats.symlinks_skipped, 0);

        DirEntry info;
        Error stat_err;
        CHECK(pal::get_file_info(pal::path_join(dst, "link.txt"), info, stat_err));
        CHECK(info.type == FileType::Regular);
        CHECK_STR(dctest::read_file(pal::path_join(dst, "link.txt")), "hello");
        CHECK(pal::is_directory(pal::path_join(dst, "dirlink")));
        CHECK_STR(dctest::read_file(pal::path_join(dst, "dirlink/inner.txt")), "inner");
    }

    // A directory symlink loop must terminate and be reported as skipped.
    {
        REQUIRE(dctest::make_symlink("..", pal::path_join(src, "sub/loop")));
        CopyOptions follow_options = options;
        follow_options.symlinks = SymlinkPolicy::Dereference;
        const std::string dst = pal::path_join(base, "dst_cycle");
        CopyCoordinator coordinator(follow_options);
        CopyStats stats;
        CHECK(coordinator.copy_tree(src, dst, stats));
        CHECK(stats.symlinks_skipped >= 1);
        CHECK_EQ(stats.files_copied, 4);
    }

    // A destination symlink that resolves inside the source must be rejected.
    {
        const std::string dst = pal::path_join(base, "dst_into_src");
        if (dctest::make_symlink(src, dst)) {
            CopyCoordinator coordinator(options);
            CopyStats stats;
            CHECK(!coordinator.copy_tree(src, dst, stats));
            CHECK(coordinator.state() == CopyState::Failed);
            CHECK(!stats.errors.empty());
        }
    }

    dctest::remove_tree(base);
    CHECK(!pal::path_exists(base));

    TEST_END("symlinks");
}
