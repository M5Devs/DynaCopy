// DynaCopy - M3 hash and verification tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "dynacopy/hash.h"
#include "test_support.h"

int main() {
    TEST_BEGIN("test_hash");

    CHECK(dynacopy::xxh64("", 0) == 0xEF46DB3751D8E999ULL);
    CHECK(dynacopy::xxh64("a", 1) == 0xD24EC4F1A98C6E5BULL);
    CHECK(dynacopy::xxh64("abc", 3) == 0x44BC2CF5AD770999ULL);
    CHECK(dynacopy::xxh64("message digest", 14) == 0x066ED728FCEEB3BEULL);
    CHECK(dynacopy::xxh64("abcdefghijklmnopqrstuvwxyz", 26) ==
          0xCFE1F278FA89835CULL);

    std::vector<unsigned char> data(100000);
    std::uint64_t state = 0x123456789abcdef0ULL;
    for (unsigned char& byte : data) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        byte = static_cast<unsigned char>(state >> 33);
    }
    const std::uint64_t expected = dynacopy::xxh64(data.data(), data.size());
    for (std::size_t chunk : {std::size_t{1}, std::size_t{3}, std::size_t{7},
                              std::size_t{31}, std::size_t{32}, std::size_t{33},
                              std::size_t{4096}, data.size()}) {
        dynacopy::XxHash64 hasher;
        std::size_t offset = 0;
        while (offset < data.size()) {
            const std::size_t amount = std::min(chunk, data.size() - offset);
            hasher.update(data.data() + offset, amount);
            offset += amount;
        }
        CHECK(hasher.digest() == expected);
    }

    const std::string root = dctest::make_temp_dir("hash");
    REQUIRE(!root.empty());
    const std::string source = dynacopy::pal::path_join(root, "source.bin");
    const std::string destination = dynacopy::pal::path_join(root, "destination.bin");
    const std::string content = "DynaCopy xxHash64 verification payload";
    REQUIRE(dctest::write_file(source, content));
    REQUIRE(dctest::write_file(destination, content));

    std::uint64_t file_hash = 0;
    dynacopy::Error err;
    CHECK(dynacopy::hash_file(source, file_hash, err));
    CHECK(err.ok());
    CHECK(file_hash == dynacopy::xxh64(content.data(), content.size()));

    CHECK(dynacopy::verify_files(source, destination, err));
    CHECK(err.ok());

    // A single-byte destination corruption must be detected as a failure.
    REQUIRE(dctest::write_file(destination, content + "!"));
    err.clear();
    CHECK(!dynacopy::verify_files(source, destination, err));
    CHECK(err.code == dynacopy::ErrorCode::IoError);
    CHECK(err.message.find("xxHash64 mismatch") != std::string::npos);

    dctest::remove_tree(root);
    TEST_END("test_hash");
}
