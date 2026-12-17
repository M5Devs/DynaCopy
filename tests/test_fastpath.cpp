// PAL whole-file copy tests: odd-sized fast paths, buffered fallback, cancel.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <string>
#include <vector>

#include "dynacopy/buffer_pool.h"
#include "dynacopy/platform.h"
#include "test_support.h"

using dynacopy::AlignedBufferPool;
using dynacopy::DirEntry;
using dynacopy::Error;
using dynacopy::ErrorCode;
using dynacopy::FileTimes;
using dynacopy::pal::FileCopyOutcome;
using dynacopy::pal::FileCopyRequest;
namespace pal = dynacopy::pal;

namespace {

bool file_matches(const std::string& source, const std::string& destination,
                  std::uint64_t expected_size) {
    DirEntry info;
    Error err;
    if (!pal::get_file_info(destination, info, err)) {
        return false;
    }
    if (info.size != expected_size) {
        return false;
    }
    if (expected_size == 0) {
        return dctest::read_file(destination).empty();
    }
    return dctest::read_file(source) == dctest::read_file(destination);
}

}  // namespace

int main() {
    TEST_BEGIN("fastpath");

    const std::string base = dctest::make_temp_dir("fastpath");
    REQUIRE(!base.empty());
    const std::string src = pal::path_join(base, "src");
    Error err;
    REQUIRE(pal::create_directory(src, err));

    AlignedBufferPool pool(1u << 20, 2);

    const struct {
        const char* name;
        std::uint64_t size;
        std::uint64_t seed;
    } cases[] = {
        {"empty.bin", 0, 1},
        {"tiny.bin", 137, 2},
        {"page.bin", 4096, 3},
        {"page_plus_one.bin", 4097, 4},
        {"odd.bin", 8ULL * 1024 * 1024 + 137, 5},
        {"exact.bin", 8ULL * 1024 * 1024, 6},
    };

    for (const auto& item : cases) {
        const std::string source_path = pal::path_join(src, item.name);
        REQUIRE(dctest::make_file(source_path, item.size, item.seed));

        DirEntry info;
        Error stat_err;
        REQUIRE(pal::get_file_info(source_path, info, stat_err));
        REQUIRE(info.size == item.size);

        AlignedBufferPool::Block block = pool.acquire();
        REQUIRE(static_cast<bool>(block));

        FileCopyRequest request;
        request.source = source_path;
        request.expected_size = info.size;
        request.preserve_timestamps = true;
        request.times = FileTimes::from_entry(info);
        request.buffer = block.data();
        request.buffer_size = block.size();
        request.fast_path_threshold = 0;  // force the fast path where supported
        request.allow_fast_path = true;

        const std::string fast_path = pal::path_join(base, std::string("fast_") + item.name);
        request.destination = fast_path;
        FileCopyOutcome fast_outcome;
        Error fast_err;
        CHECK(pal::copy_file(request, fast_outcome, fast_err));
        CHECK(fast_err.ok());
        CHECK_EQ(fast_outcome.bytes_copied, item.size);
        CHECK(file_matches(source_path, fast_path, item.size));

        const std::string buffered_path =
            pal::path_join(base, std::string("buffered_") + item.name);
        request.destination = buffered_path;
        request.allow_fast_path = false;
        FileCopyOutcome buffered_outcome;
        Error buffered_err;
        CHECK(pal::copy_file(request, buffered_outcome, buffered_err));
        CHECK_EQ(buffered_outcome.bytes_copied, item.size);
        CHECK(file_matches(source_path, buffered_path, item.size));
    }

    // A stale size hint must not leave the destination preallocated beyond the
    // bytes actually copied by the buffered path.
    {
        const std::string source_path = pal::path_join(src, "tiny.bin");
        DirEntry info;
        Error stat_err;
        REQUIRE(pal::get_file_info(source_path, info, stat_err));
        AlignedBufferPool::Block block = pool.acquire();
        REQUIRE(static_cast<bool>(block));

        FileCopyRequest request;
        request.source = source_path;
        request.destination = pal::path_join(base, "stale_hint.bin");
        request.expected_size = info.size + 4096;
        request.preserve_timestamps = true;
        request.times = FileTimes::from_entry(info);
        request.buffer = block.data();
        request.buffer_size = block.size();
        request.allow_fast_path = false;

        FileCopyOutcome outcome;
        Error copy_err;
        CHECK(pal::copy_file(request, outcome, copy_err));
        CHECK_EQ(outcome.bytes_copied, info.size);
        CHECK(file_matches(source_path, request.destination, info.size));
    }

    // Cancellation is observed between chunks and removes the partial file.
    {
        const std::string source_path = pal::path_join(src, "odd.bin");
        DirEntry info;
        Error stat_err;
        REQUIRE(pal::get_file_info(source_path, info, stat_err));
        AlignedBufferPool::Block block = pool.acquire();
        REQUIRE(static_cast<bool>(block));

        bool cancel = false;
        pal::CopyControl control;
        control.should_cancel = [&cancel] { return cancel; };
        control.pause_gate = [] { return true; };
        control.on_bytes = [&cancel](std::uint64_t) { cancel = true; };

        FileCopyRequest request;
        request.source = source_path;
        request.destination = pal::path_join(base, "cancelled.bin");
        request.expected_size = info.size;
        request.times = FileTimes::from_entry(info);
        request.buffer = block.data();
        request.buffer_size = block.size();
        request.allow_fast_path = false;  // deterministic chunk-by-chunk control
        request.control = &control;

        FileCopyOutcome outcome;
        Error cancel_err;
        CHECK(!pal::copy_file(request, outcome, cancel_err));
        CHECK(cancel_err.code == ErrorCode::Cancelled);
        CHECK(!pal::path_exists(request.destination));
    }

    dctest::remove_tree(base);
    CHECK(!pal::path_exists(base));

    TEST_END("fastpath");
}
