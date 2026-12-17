// Tests for the platform abstraction layer.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <string>

#include "dynacopy/platform.h"
#include "test_support.h"

using dynacopy::DirEntry;
using dynacopy::Error;
using dynacopy::ErrorCode;
using dynacopy::FileType;
namespace pal = dynacopy::pal;

int main() {
    TEST_BEGIN("pal");

    const std::string root = dctest::make_temp_dir("pal");
    REQUIRE(!root.empty());

    Error err;
    const std::string level_a = pal::path_join(root, "a");
    const std::string level_b = pal::path_join(level_a, "b");
    const std::string level_c = pal::path_join(level_b, "c");
    CHECK(pal::create_directories(level_c, err));
    CHECK(pal::is_directory(level_c));
    CHECK(pal::path_exists(level_b));

    const std::string file = pal::path_join(level_c, "data.bin");
    std::string payload;
    payload.reserve(10000);
    for (int i = 0; i < 10000; ++i) {
        payload.push_back(static_cast<char>(i * 7));
    }
    CHECK(dctest::write_file(file, payload));
    CHECK_EQ(dctest::read_file(file).size(), payload.size());
    CHECK(dctest::read_file(file) == payload);

    DirEntry info;
    Error info_err;
    CHECK(pal::get_file_info(file, info, info_err));
    CHECK(info.type == FileType::Regular);
    CHECK_EQ(info.size, payload.size());

    // preallocate sets logical length; truncate shrinks it.
    const std::string big = pal::path_join(root, "big.bin");
    {
        Error open_err;
        pal::FileHandle handle =
            pal::open_file(big, pal::OpenMode::WriteCreateTruncate, open_err);
        REQUIRE(handle.valid());
        Error alloc_err;
        CHECK(handle.preallocate(1024 * 1024, alloc_err));
    }
    {
        DirEntry big_info;
        Error stat_err;
        CHECK(pal::get_file_info(big, big_info, stat_err));
        CHECK_EQ(big_info.size, 1024 * 1024);
    }
    {
        Error open_err;
        pal::FileHandle handle = pal::open_file(big, pal::OpenMode::WriteCreate, open_err);
        REQUIRE(handle.valid());
        Error trunc_err;
        CHECK(handle.truncate(1234, trunc_err));
    }
    {
        DirEntry big_info;
        Error stat_err;
        CHECK(pal::get_file_info(big, big_info, stat_err));
        CHECK_EQ(big_info.size, 1234);
    }

    // Timestamp round-trip (seconds exact, nanoseconds within 1 ms tolerance).
    const std::int64_t stamp = 1000000000;
    CHECK(dctest::set_mtime(file, stamp, 123456789));
    {
        DirEntry time_info;
        Error stat_err;
        CHECK(pal::get_file_info(file, time_info, stat_err));
        CHECK_EQ(time_info.mtime_sec, stamp);
        const long long nanos_delta =
            static_cast<long long>(time_info.mtime_nsec) - 123456789LL;
        CHECK(nanos_delta <= 1000000LL && nanos_delta >= -1000000LL);
    }

    // Directory enumeration.
    const std::string list_dir = pal::path_join(root, "list");
    CHECK(pal::create_directory(list_dir, err));
    CHECK(dctest::write_file(pal::path_join(list_dir, "one.txt"), std::string("1")));
    CHECK(dctest::make_file(pal::path_join(list_dir, "two.bin"), 5000, 42));
    CHECK(pal::create_directory(pal::path_join(list_dir, "sub"), err));
    {
        Error open_err;
        std::unique_ptr<pal::DirReader> reader = pal::DirReader::open(list_dir, open_err);
        REQUIRE(reader != nullptr);
        DirEntry entry;
        Error next_err;
        int files = 0;
        int dirs = 0;
        bool saw_two = false;
        while (reader->next(entry, next_err)) {
            if (entry.type == FileType::Directory) {
                ++dirs;
                CHECK_STR(entry.name, "sub");
            } else {
                ++files;
                if (entry.name == "two.bin") {
                    saw_two = true;
                    CHECK_EQ(entry.size, 5000);
                }
            }
        }
        CHECK(next_err.ok());
        CHECK_EQ(files, 2);
        CHECK_EQ(dirs, 1);
        CHECK(saw_two);
    }

    // Symlinks are reported with their own type, not the target's.
    const std::string link = pal::path_join(root, "link");
    if (dctest::make_symlink(file, link)) {
        DirEntry link_info;
        Error stat_err;
        CHECK(pal::get_file_info(link, link_info, stat_err));
        CHECK(link_info.type == FileType::Symlink);

        Error open_err;
        std::unique_ptr<pal::DirReader> reader = pal::DirReader::open(root, open_err);
        REQUIRE(reader != nullptr);
        DirEntry entry;
        Error next_err;
        bool found = false;
        while (reader->next(entry, next_err)) {
            if (entry.name == "link") {
                found = true;
                CHECK(entry.type == FileType::Symlink);
            }
        }
        CHECK(found);
    }

    // Missing file is classified as NotFound.
    {
        Error open_err;
        pal::FileHandle handle =
            pal::open_file(pal::path_join(root, "does-not-exist"), pal::OpenMode::Read, open_err);
        CHECK(!handle.valid());
        CHECK(open_err.code == ErrorCode::NotFound);
    }

#if defined(_WIN32)
    CHECK_STR(pal::normalize_path("C:/a//b/./c/../d"), "C:\\a\\b\\d");
    CHECK_STR(pal::normalize_path("C:..\\a"), "C:..\\a");
    CHECK_STR(pal::normalize_path("..\\a\\..\\b"), "..\\b");
    CHECK_STR(pal::normalize_path("\\\\server\\share\\a\\..\\..\\b"),
              "\\\\server\\share\\b");
    CHECK_STR(pal::path_join("C:\\a", "b"), "C:\\a\\b");
    CHECK_STR(pal::normalize_path("\\\\?\\C:\\"), "\\\\?\\C:\\");
    CHECK_STR(pal::path_parent("C:\\a\\b\\c.txt"), "C:\\a\\b");
    CHECK_STR(pal::path_parent("\\\\?\\C:\\a"), "\\\\?\\C:\\");
    CHECK_STR(pal::path_parent("\\\\?\\C:\\a\\b"), "\\\\?\\C:\\a");
    CHECK_STR(pal::path_parent("\\\\?\\UNC\\server\\share\\a"),
              "\\\\?\\UNC\\server\\share");
    CHECK_STR(pal::path_filename("C:\\a\\b\\c.txt"), "c.txt");
    CHECK(pal::path_is_absolute("C:\\x"));
    CHECK(!pal::path_is_absolute("x"));
#else
    CHECK_STR(pal::normalize_path("/a//b/./c/../d"), "/a/b/d");
    CHECK_STR(pal::path_join("/a", "b"), "/a/b");
    CHECK_STR(pal::path_join("/a/", "b"), "/a/b");
    CHECK_STR(pal::path_filename("/a/b/c.txt"), "c.txt");
    CHECK_STR(pal::path_parent("/a/b/c.txt"), "/a/b");
    CHECK(pal::path_is_absolute("/x"));
    CHECK(!pal::path_is_absolute("x"));
    CHECK_STR(pal::absolute_path("/x/./y"), "/x/y");
#endif
    {
        const std::string absolute = pal::absolute_path("relative/x");
        CHECK(!absolute.empty());
        CHECK(pal::path_is_absolute(absolute));
    }

    dctest::remove_tree(root);
    CHECK(!pal::path_exists(root));

    TEST_END("pal");
}
