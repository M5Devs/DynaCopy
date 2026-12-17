// DynaCopy - M3 sync, mirror, move and dry-run tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "dynacopy/coordinator.h"
#include "test_support.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

std::string join(const std::string& root, const std::string& child) {
    return dynacopy::pal::path_join(root, child);
}

bool make_dirs(const std::string& path) {
    dynacopy::Error err;
    return dynacopy::pal::create_directories(path, err);
}

bool exists(const std::string& path) {
    return dynacopy::pal::path_exists(path);
}

bool file_info(const std::string& path, dynacopy::DirEntry& info) {
    dynacopy::Error err;
    return dynacopy::pal::get_file_info(path, info, err);
}

dynacopy::CopyStats run_copy(const std::string& source, const std::string& destination,
                             const dynacopy::CopyOptions& options, bool& ok) {
    dynacopy::CopyCoordinator coordinator(options);
    dynacopy::CopyStats stats;
    ok = coordinator.copy_tree(source, destination, stats);
    return stats;
}

}  // namespace

int main() {
    TEST_BEGIN("test_modes");

    const std::string root = dctest::make_temp_dir("modes");
    REQUIRE(!root.empty());

    // --- Verify integration and sync ---------------------------------------
    const std::string sync_src = join(root, "sync_src");
    const std::string sync_dst = join(root, "sync_dst");
    REQUIRE(make_dirs(join(sync_src, "sub")));
    REQUIRE(make_dirs(join(sync_src, "empty")));
    REQUIRE(dctest::write_file(join(sync_src, "a.txt"), "alpha"));
    REQUIRE(dctest::make_file(join(sync_src, "sub/b.bin"), 1024 * 1024, 11));
    REQUIRE(dctest::set_mtime(join(sync_src, "a.txt"), 1600000000));
    REQUIRE(dctest::set_mtime(join(sync_src, "sub/b.bin"), 1600000001));

    dynacopy::CopyOptions options;
    options.threads = 2;
    options.verify = true;
    bool ok = false;
    dynacopy::CopyStats stats = run_copy(sync_src, sync_dst, options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_copied, 2);
    CHECK_EQ(stats.files_verified, 2);
    CHECK_EQ(stats.dirs_created, 2);
    std::string message;
    CHECK(dctest::verify_trees_equal(sync_src, sync_dst, true, message));

    dynacopy::DirEntry before_a;
    dynacopy::DirEntry before_b;
    REQUIRE(file_info(join(sync_dst, "a.txt"), before_a));
    REQUIRE(file_info(join(sync_dst, "sub/b.bin"), before_b));
    const std::uint64_t initial_bytes =
        static_cast<std::uint64_t>(before_a.size) + static_cast<std::uint64_t>(before_b.size);

    options.sync = true;
    stats = run_copy(sync_src, sync_dst, options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_copied, 0);
    CHECK_EQ(stats.files_skipped, 2);
    CHECK_EQ(stats.bytes_skipped, initial_bytes);
    CHECK_EQ(stats.files_verified, 0);

    dynacopy::DirEntry after_skip_a;
    REQUIRE(file_info(join(sync_dst, "a.txt"), after_skip_a));
    CHECK_EQ(after_skip_a.mtime_sec, before_a.mtime_sec);
    CHECK_STR(dctest::read_file(join(sync_dst, "a.txt")), "alpha");

    // Changed source (and a newer mtime) must be copied.
    REQUIRE(dctest::write_file(join(sync_src, "a.txt"), "alpha changed"));
    REQUIRE(dctest::set_mtime(join(sync_src, "a.txt"), 1700000000));
    stats = run_copy(sync_src, sync_dst, options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_copied, 1);
    CHECK_EQ(stats.files_skipped, 1);
    CHECK_STR(dctest::read_file(join(sync_dst, "a.txt")), "alpha changed");
    dynacopy::DirEntry updated_a;
    REQUIRE(file_info(join(sync_dst, "a.txt"), updated_a));
    CHECK_EQ(updated_a.mtime_sec, 1700000000);

    // A size change must be copied even when the source mtime is older.
    REQUIRE(dctest::make_file(join(sync_src, "sub/b.bin"), 2 * 1024 * 1024, 12));
    REQUIRE(dctest::set_mtime(join(sync_src, "sub/b.bin"), 1500000000));
    stats = run_copy(sync_src, sync_dst, options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_copied, 1);
    CHECK_EQ(stats.files_skipped, 1);
    dynacopy::DirEntry updated_b;
    REQUIRE(file_info(join(sync_dst, "sub/b.bin"), updated_b));
    CHECK_EQ(updated_b.size, 2ULL * 1024 * 1024);

    // Equal size with a destination mtime newer than the source is skipped.
    REQUIRE(dctest::set_mtime(join(sync_src, "sub/b.bin"), 1400000000));
    stats = run_copy(sync_src, sync_dst, options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_copied, 0);
    CHECK_EQ(stats.files_skipped, 2);

    // --- Mirror -------------------------------------------------------------
    const std::string mirror_src = join(root, "mirror_src");
    const std::string mirror_dst = join(root, "mirror_dst");
    REQUIRE(make_dirs(join(mirror_src, "sub")));
    REQUIRE(make_dirs(join(mirror_src, "node_modules")));
    REQUIRE(make_dirs(join(mirror_src, "logs")));
    REQUIRE(dctest::write_file(join(mirror_src, "keep.txt"), "keep"));
    REQUIRE(dctest::make_file(join(mirror_src, "sub/keep.bin"), 4096, 21));
    REQUIRE(dctest::write_file(join(mirror_src, "node_modules/source-only.tmp"), "src"));
    REQUIRE(dctest::write_file(join(mirror_src, "logs/ignored.log"), "src"));

    dynacopy::CopyOptions mirror_options;
    mirror_options.threads = 2;
    mirror_options.excludes = {"node_modules/", "*.log"};
    stats = run_copy(mirror_src, mirror_dst, mirror_options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_copied, 2);

    REQUIRE(make_dirs(join(mirror_dst, "extra_dir")));
    REQUIRE(make_dirs(join(mirror_dst, "node_modules")));
    REQUIRE(make_dirs(join(mirror_dst, "logs")));
    REQUIRE(dctest::write_file(join(mirror_dst, "extra.txt"), "extra"));
    REQUIRE(dctest::write_file(join(mirror_dst, "extra_dir/old.txt"), "old"));
    REQUIRE(dctest::write_file(join(mirror_dst, "sub/extra2.txt"), "extra2"));
    REQUIRE(dctest::write_file(join(mirror_dst, "node_modules/protected.tmp"), "keep"));
    REQUIRE(dctest::write_file(join(mirror_dst, "logs/protected.log"), "keep"));

    mirror_options.mirror = true;
    mirror_options.sync = true;
    stats = run_copy(mirror_src, mirror_dst, mirror_options, ok);
    CHECK(ok);
    CHECK(stats.files_deleted >= 3);
    CHECK(stats.dirs_deleted >= 1);
    CHECK(!exists(join(mirror_dst, "extra.txt")));
    CHECK(!exists(join(mirror_dst, "extra_dir")));
    CHECK(!exists(join(mirror_dst, "sub/extra2.txt")));
    CHECK(exists(join(mirror_dst, "node_modules/protected.tmp")));
    CHECK(exists(join(mirror_dst, "logs/protected.log")));
    CHECK(exists(join(mirror_dst, "keep.txt")));
    CHECK(exists(join(mirror_dst, "sub/keep.bin")));

    // Include whitelists also protect destination-only entries from mirror.
    const std::string include_src = join(root, "include_src");
    const std::string include_dst = join(root, "include_dst");
    REQUIRE(make_dirs(join(include_src, "sub")));
    REQUIRE(dctest::write_file(join(include_src, "a.txt"), "a"));
    REQUIRE(dctest::write_file(join(include_src, "a.log"), "a"));
    REQUIRE(dctest::write_file(join(include_src, "sub/b.txt"), "b"));
    REQUIRE(dctest::write_file(join(include_src, "sub/b.log"), "b"));
    dynacopy::CopyOptions include_options;
    include_options.threads = 2;
    include_options.includes = {"*.txt"};
    stats = run_copy(include_src, include_dst, include_options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_copied, 2);
    REQUIRE(make_dirs(join(include_dst, "sub")));
    REQUIRE(dctest::write_file(join(include_dst, "sub/keep.log"), "dest-only"));
    include_options.mirror = true;
    include_options.sync = true;
    stats = run_copy(include_src, include_dst, include_options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_deleted, 0);
    CHECK(exists(join(include_dst, "sub/keep.log")));

#if !defined(_WIN32)
    // Root and source-ancestor destinations are refused before any deletion.
    stats = run_copy(mirror_src, "/", mirror_options, ok);
    CHECK(!ok);
    CHECK(!stats.errors.empty());
    stats = run_copy(mirror_src, root, mirror_options, ok);
    CHECK(!ok);
    CHECK(exists(mirror_src));
#endif

    // --- Move ---------------------------------------------------------------
    const std::string move_src = join(root, "move_src");
    const std::string move_dst = join(root, "move_dst");
    REQUIRE(make_dirs(join(move_src, "sub")));
    REQUIRE(make_dirs(join(move_src, "empty")));
    REQUIRE(dctest::write_file(join(move_src, "a.txt"), "move-a"));
    REQUIRE(dctest::write_file(join(move_src, "sub/b.txt"), "move-b"));
    dynacopy::CopyOptions move_options;
    move_options.threads = 2;
    move_options.move = true;
    move_options.verify = true;
    stats = run_copy(move_src, move_dst, move_options, ok);
    CHECK(ok);
    CHECK_EQ(stats.files_copied, 2);
    CHECK_EQ(stats.files_verified, 2);
    CHECK_EQ(stats.files_deleted, 2);
    CHECK(!exists(move_src));
    CHECK(exists(join(move_dst, "a.txt")));
    CHECK(exists(join(move_dst, "sub/b.txt")));

    // Excluded source data is never deleted by move.
    const std::string filtered_move_src = join(root, "filtered_move_src");
    const std::string filtered_move_dst = join(root, "filtered_move_dst");
    REQUIRE(make_dirs(filtered_move_src));
    REQUIRE(dctest::write_file(join(filtered_move_src, "keep.txt"), "keep"));
    REQUIRE(dctest::write_file(join(filtered_move_src, "skip.log"), "skip"));
    dynacopy::CopyOptions filtered_move_options;
    filtered_move_options.threads = 2;
    filtered_move_options.move = true;
    filtered_move_options.excludes = {"*.log"};
    stats = run_copy(filtered_move_src, filtered_move_dst, filtered_move_options, ok);
    CHECK(ok);
    CHECK(!exists(join(filtered_move_src, "keep.txt")));
    CHECK(exists(join(filtered_move_src, "skip.log")));
    CHECK(exists(filtered_move_src));
    CHECK(exists(join(filtered_move_dst, "keep.txt")));
    CHECK(!exists(join(filtered_move_dst, "skip.log")));

#if !defined(_WIN32)
    if (::geteuid() != 0) {
        const std::string failed_src = join(root, "failed_move_src");
        const std::string failed_dst = join(root, "failed_move_dst");
        const std::string locked = join(failed_src, "locked.txt");
        REQUIRE(make_dirs(failed_src));
        REQUIRE(dctest::write_file(locked, "cannot read"));
        REQUIRE(::chmod(locked.c_str(), 0000) == 0);
        dynacopy::CopyOptions failed_options;
        failed_options.threads = 1;
        failed_options.move = true;
        stats = run_copy(failed_src, failed_dst, failed_options, ok);
        CHECK(!ok);
        CHECK(stats.files_failed >= 1);
        CHECK(exists(locked));
        ::chmod(locked.c_str(), 0600);
    }
#endif

    // --- Dry run ------------------------------------------------------------
    const std::string dry_src = join(root, "dry_src");
    const std::string dry_dst = join(root, "dry_dst");
    REQUIRE(make_dirs(join(dry_src, "sub")));
    REQUIRE(dctest::write_file(join(dry_src, "a.txt"), "dry"));
    REQUIRE(dctest::write_file(join(dry_src, "sub/b.txt"), "dry-b"));
    dynacopy::CopyOptions dry_options;
    dry_options.threads = 2;
    dry_options.dry_run = true;
    dry_options.mirror = true;
    dry_options.move = true;
    stats = run_copy(dry_src, dry_dst, dry_options, ok);
    CHECK(ok);
    CHECK(!exists(dry_dst));
    CHECK(exists(join(dry_src, "a.txt")));
    CHECK(exists(join(dry_src, "sub/b.txt")));
    CHECK_EQ(stats.files_copied, 2);
    CHECK_EQ(stats.files_deleted, 2);

    // Dry-run mirror leaves an existing destination extra untouched.
    REQUIRE(dctest::write_file(join(mirror_dst, "dry-extra.txt"), "extra"));
    stats = run_copy(mirror_src, mirror_dst, dry_options, ok);
    CHECK(ok);
    CHECK(exists(join(mirror_dst, "dry-extra.txt")));
    CHECK(stats.files_deleted >= 1);

    dctest::remove_tree(root);
    TEST_END("test_modes");
}
