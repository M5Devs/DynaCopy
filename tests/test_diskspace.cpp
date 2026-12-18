// DynaCopy - M7 pre-copy disk space checks.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <string>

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

bool contains(const std::vector<std::string>& values, const std::string& needle) {
    for (const std::string& value : values) {
        if (value.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

}  // namespace

int main() {
    TEST_BEGIN("test_diskspace");

    const std::string root = dctest::make_temp_dir("diskspace");
    REQUIRE(!root.empty());

    // --- PAL volume query --------------------------------------------------
    dynacopy::pal::DiskSpaceInfo info;
    dynacopy::Error err;
    CHECK(dynacopy::pal::get_disk_space(root, info, err));
    CHECK(info.total_bytes > 0);
    CHECK(info.available_bytes > 0);
    CHECK(info.available_bytes <= info.total_bytes);
    CHECK(dynacopy::pal::get_available_disk_space(root) > 0);

    // A destination that does not exist yet resolves through its ancestor.
    dynacopy::pal::DiskSpaceInfo future;
    err.clear();
    CHECK(dynacopy::pal::get_disk_space(join(root, "not/created/yet"), future, err));
    CHECK(future.available_bytes > 0);

    dynacopy::pal::DiskSpaceInfo empty;
    err.clear();
    CHECK(!dynacopy::pal::get_disk_space("", empty, err));
    CHECK(err.code == dynacopy::ErrorCode::InvalidArgument);
    CHECK_EQ(dynacopy::pal::get_available_disk_space(""), 0);

    // --- Pure comparison ---------------------------------------------------
    dynacopy::DiskSpaceCheck check = dynacopy::evaluate_disk_space(100, 99);
    CHECK(check.checked);
    CHECK(!check.sufficient);
    CHECK_EQ(check.required_bytes, 100);
    CHECK_EQ(check.available_bytes, 99);
    check = dynacopy::evaluate_disk_space(100, 100);
    CHECK(check.sufficient);
    check = dynacopy::evaluate_disk_space(0, 0);
    CHECK(check.sufficient);

    // --- Requirement estimation -------------------------------------------
    const std::string source = join(root, "source");
    const std::string nested = join(source, "nested");
    REQUIRE(make_dirs(nested));
    REQUIRE(dctest::make_file(join(source, "a.bin"), 1000, 1));
    REQUIRE(dctest::make_file(join(source, "nested/b.bin"), 2000, 2));

    std::uint64_t required = 0;
    CHECK(dynacopy::estimate_required_bytes({source}, required));
    CHECK_EQ(required, 3000);

    check = dynacopy::check_disk_space({source}, root);
    CHECK(check.checked);
    CHECK_EQ(check.required_bytes, 3000);
    CHECK(check.sufficient);

    // --- Coordinator gate --------------------------------------------------
    const std::string destination = join(root, "destination");
    {
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.available_bytes_override = 1024;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(!coordinator.copy_tree(source, destination, stats));
        CHECK(coordinator.state() == dynacopy::CopyState::Failed);
        CHECK(contains(stats.errors, "insufficient disk space"));
        CHECK(contains(stats.errors, "required"));
        CHECK(contains(stats.errors, "available"));
        CHECK(!dynacopy::pal::path_exists(destination));
    }

    // --skip-space-check bypasses the comparison.
    {
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.available_bytes_override = 1024;
        options.skip_space_check = true;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(source, destination, stats));
        CHECK_EQ(stats.files_copied, 2);
        CHECK(dynacopy::pal::path_exists(join(destination, "nested/b.bin")));
    }

    // A confirmation hook can override the warning.
    {
        const std::string second = join(root, "destination2");
        bool asked = false;
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.available_bytes_override = 1024;
        options.disk_space_confirmation = [&asked](const dynacopy::DiskSpaceCheck& value) {
            asked = true;
            CHECK_EQ(value.required_bytes, 3000);
            CHECK_EQ(value.available_bytes, 1024);
            CHECK(!value.sufficient);
            return true;
        };
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(source, second, stats));
        CHECK(asked);
        CHECK_EQ(stats.files_copied, 2);
    }

    // Declining the confirmation fails the copy.
    {
        const std::string third = join(root, "destination3");
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.available_bytes_override = 1024;
        options.disk_space_confirmation = [](const dynacopy::DiskSpaceCheck&) {
            return false;
        };
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(!coordinator.copy_tree(source, third, stats));
        CHECK(contains(stats.errors, "insufficient disk space"));
        CHECK(!dynacopy::pal::path_exists(third));
    }

    // Dry runs never fail on space.
    {
        const std::string planned = join(root, "destination4");
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.dry_run = true;
        options.available_bytes_override = 1024;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(coordinator.copy_tree(source, planned, stats));
        CHECK_EQ(stats.files_copied, 2);
        CHECK(!dynacopy::pal::path_exists(planned));
    }

    // Batched copies check the aggregate requirement once.
    {
        const std::string batch_dst = join(root, "batch_destination");
        dynacopy::CopyOptions options;
        options.threads = 1;
        options.available_bytes_override = 1024;
        dynacopy::CopyCoordinator coordinator(options);
        dynacopy::CopyStats stats;
        CHECK(!coordinator.copy_paths({source}, batch_dst, stats));
        CHECK(contains(stats.errors, "insufficient disk space"));
    }

    dctest::remove_tree(root);
    TEST_END("test_diskspace");
}
