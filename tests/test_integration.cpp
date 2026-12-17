// End-to-end integration test: build a tree, copy it, verify integrity.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <string>
#include <vector>

#include "dynacopy/coordinator.h"
#include "dynacopy/platform.h"
#include "test_support.h"

using dynacopy::CopyCoordinator;
using dynacopy::CopyOptions;
using dynacopy::CopyState;
using dynacopy::CopyStats;
using dynacopy::DirEntry;
using dynacopy::Error;
namespace pal = dynacopy::pal;

namespace {

struct SourceTree {
    std::string root;
    std::string nested;
    std::string deeper;
    std::string empty_dir;
    std::vector<std::string> files;
    std::uint64_t expected_bytes = 0;
    std::uint64_t expected_files = 0;
    std::uint64_t expected_dirs = 0;
};

bool build_source_tree(SourceTree& tree) {
    Error err;
    if (!pal::create_directories(tree.empty_dir, err)) {
        return false;
    }

    const std::uint64_t medium_size = 10ULL * 1024 * 1024 + 123;
    const struct {
        std::string path;
        std::uint64_t size;
        std::uint64_t seed;
    } definitions[] = {
        {pal::path_join(tree.root, "empty.dat"), 0, 1},
        {pal::path_join(tree.root, "small.txt"), 137, 2},
        {pal::path_join(tree.root, "medium.bin"), medium_size, 3},
        {pal::path_join(tree.nested, "a.txt"), 1000, 4},
        {pal::path_join(tree.deeper, "b.bin"), 64 * 1024 + 7, 5},
    };

    tree.expected_bytes = 0;
    for (const auto& definition : definitions) {
        if (!dctest::make_file(definition.path, definition.size, definition.seed)) {
            return false;
        }
        tree.files.push_back(definition.path);
        tree.expected_bytes += definition.size;
    }
    tree.expected_files = sizeof(definitions) / sizeof(definitions[0]);
    tree.expected_dirs = 3;  // nested, deeper, empty_dir

    const std::int64_t base_time = 978307200;  // 2001-01-01T00:00:00Z
    for (std::size_t i = 0; i < tree.files.size(); ++i) {
        if (!dctest::set_mtime(tree.files[i],
                               base_time + static_cast<std::int64_t>(i) * 86400)) {
            return false;
        }
    }
    if (!dctest::set_mtime(tree.empty_dir, base_time + 1000) ||
        !dctest::set_mtime(tree.deeper, base_time + 2000) ||
        !dctest::set_mtime(tree.nested, base_time + 3000) ||
        !dctest::set_mtime(tree.root, base_time + 4000)) {
        return false;
    }
    return true;
}

}  // namespace

int main() {
    TEST_BEGIN("integration");

    const std::string base = dctest::make_temp_dir("integration");
    REQUIRE(!base.empty());

    SourceTree source;
    source.root = pal::path_join(base, "src");
    source.nested = pal::path_join(source.root, "nested");
    source.deeper = pal::path_join(source.nested, "deeper");
    source.empty_dir = pal::path_join(source.deeper, "empty_dir");
    REQUIRE(build_source_tree(source));

    {
        CopyCoordinator invalid(CopyOptions{});
        CopyStats invalid_stats;
        CHECK(!invalid.copy_tree("", pal::path_join(base, "invalid_dst"), invalid_stats));
        CHECK(invalid.state() == CopyState::Failed);
        CHECK(!invalid_stats.errors.empty());
    }

    CopyOptions options;
    options.threads = 4;
    options.buffer_size = 64 * 1024;

    const std::string dst = pal::path_join(base, "dst");
    CopyCoordinator coordinator(options);
    CopyStats stats;
    CHECK(coordinator.copy_tree(source.root, dst, stats));
    CHECK_EQ(stats.files_copied, source.expected_files);
    CHECK_EQ(stats.files_failed, 0);
    CHECK_EQ(stats.dirs_created, source.expected_dirs);
    CHECK_EQ(stats.bytes_copied, source.expected_bytes);
    CHECK(stats.errors.empty());
    CHECK(stats.elapsed_seconds >= 0.0);

    std::string message;
    CHECK(dctest::verify_trees_equal(source.root, dst, true, message));
    if (!message.empty()) {
        std::fprintf(stderr, "  tree mismatch: %s\n", message.c_str());
    }
    CHECK(pal::is_directory(pal::path_join(dst, "nested")));
    CHECK(pal::is_directory(pal::path_join(pal::path_join(dst, "nested"), "deeper")));
    CHECK(pal::is_directory(
        pal::path_join(pal::path_join(pal::path_join(dst, "nested"), "deeper"), "empty_dir")));

    // Empty files stay empty.
    CHECK_EQ(dctest::read_file(pal::path_join(dst, "empty.dat")).size(), 0);

#if defined(_WIN32)
    // Windows long-path coverage: build a source deeper than MAX_PATH (260)
    // and verify the \\?\ translation works for scan, create and copy.
    {
        const std::string long_src = pal::path_join(base, "long_src");
        std::string deep_src = long_src;
        std::vector<std::string> segments;
        for (int i = 0; i < 10; ++i) {
            const std::string segment =
                "segment_" + std::to_string(i) + "_0123456789abcdef";
            segments.push_back(segment);
            deep_src = pal::path_join(deep_src, segment);
        }
        Error long_err;
        REQUIRE(pal::create_directories(deep_src, long_err));
        REQUIRE(dctest::write_file(pal::path_join(deep_src, "payload.txt"),
                                   "long-path-ok"));
        const std::string long_dst = pal::path_join(base, "long_dst");
        CopyCoordinator long_coordinator(options);
        CopyStats long_stats;
        CHECK(long_coordinator.copy_tree(long_src, long_dst, long_stats));
        CHECK_EQ(long_stats.files_copied, 1);
        std::string deep_dst = long_dst;
        for (const std::string& segment : segments) {
            deep_dst = pal::path_join(deep_dst, segment);
        }
        CHECK_STR(dctest::read_file(pal::path_join(deep_dst, "payload.txt")),
                  "long-path-ok");
    }
#endif

    // --- overwrite semantics -------------------------------------------------
    const std::string dst_small = pal::path_join(dst, "small.txt");
    REQUIRE(dctest::write_file(dst_small, std::string("garbage")));

    CopyOptions skip_options = options;
    skip_options.overwrite = false;
    CopyCoordinator skip_coordinator(skip_options);
    CopyStats skip_stats;
    CHECK(skip_coordinator.copy_tree(source.root, dst, skip_stats));
    CHECK_EQ(skip_stats.files_copied, 0);
    CHECK_EQ(skip_stats.files_skipped, source.expected_files);
    CHECK_STR(dctest::read_file(dst_small), "garbage");

    CopyCoordinator overwrite_coordinator(options);
    CopyStats overwrite_stats;
    CHECK(overwrite_coordinator.copy_tree(source.root, dst, overwrite_stats));
    CHECK_EQ(overwrite_stats.files_copied, source.expected_files);
    CHECK(dctest::read_file(dst_small) ==
          dctest::read_file(pal::path_join(source.root, "small.txt")));

    // --- timestamp policy ----------------------------------------------------
    const std::string dst_no_times = pal::path_join(base, "dst_no_times");
    CopyOptions no_time_options = options;
    no_time_options.preserve_timestamps = false;
    CopyCoordinator no_time_coordinator(no_time_options);
    CopyStats no_time_stats;
    CHECK(no_time_coordinator.copy_tree(source.root, dst_no_times, no_time_stats));
    std::string no_time_message;
    CHECK(dctest::verify_trees_equal(source.root, dst_no_times, false, no_time_message));
    DirEntry src_small;
    DirEntry dst_small_info;
    Error stat_err;
    CHECK(pal::get_file_info(pal::path_join(source.root, "small.txt"), src_small, stat_err));
    stat_err.clear();
    CHECK(pal::get_file_info(pal::path_join(dst_no_times, "small.txt"), dst_small_info, stat_err));
    CHECK(dst_small_info.mtime_sec != src_small.mtime_sec);

    // --- invalid destinations are rejected -----------------------------------
    CopyStats inside_stats;
    CHECK(!coordinator.copy_tree(source.root, pal::path_join(source.root, "inside"), inside_stats));
    CHECK(!inside_stats.errors.empty());

    CopyStats same_stats;
    CHECK(!coordinator.copy_tree(source.root, source.root, same_stats));
    CHECK(!same_stats.errors.empty());

#if defined(_WIN32)
    // Windows paths are case-insensitive; a differently-cased destination is
    // still the source directory and must be rejected.
    CopyStats case_stats;
    CHECK(!coordinator.copy_tree(source.root, pal::path_join(base, "SRC"), case_stats));
    CHECK(!case_stats.errors.empty());
#endif

    // --- determinism across thread counts ------------------------------------
    const std::string dst_single = pal::path_join(base, "dst_single");
    CopyOptions single_options = options;
    single_options.threads = 1;
    CopyCoordinator single_coordinator(single_options);
    CopyStats single_stats;
    CHECK(single_coordinator.copy_tree(source.root, dst_single, single_stats));
    std::string single_message;
    CHECK(dctest::verify_trees_equal(source.root, dst_single, true, single_message));

    const std::string dst_many = pal::path_join(base, "dst_many");
    CopyOptions many_options = options;
    many_options.threads = 8;
    CopyCoordinator many_coordinator(many_options);
    CopyStats many_stats;
    CHECK(many_coordinator.copy_tree(source.root, dst_many, many_stats));
    std::string many_message;
    CHECK(dctest::verify_trees_equal(source.root, dst_many, true, many_message));

    // --- forced fast path (odd sizes, platform acceleration) ----------------
    const std::string dst_fast = pal::path_join(base, "dst_fast");
    CopyOptions fast_options = options;
    fast_options.fast_path_threshold = 0;
    CopyCoordinator fast_coordinator(fast_options);
    CopyStats fast_stats;
    CHECK(fast_coordinator.copy_tree(source.root, dst_fast, fast_stats));
    CHECK_EQ(fast_stats.files_copied, source.expected_files);
    CHECK_EQ(fast_stats.bytes_copied, source.expected_bytes);
    std::string fast_message;
    CHECK(dctest::verify_trees_equal(source.root, dst_fast, true, fast_message));

    dctest::remove_tree(base);
    CHECK(!pal::path_exists(base));

    TEST_END("integration");
}
