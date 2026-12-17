// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// In-tree xxHash64 implementation and file verification helpers.

#ifndef DYNACOPY_HASH_H
#define DYNACOPY_HASH_H

#include <cstddef>
#include <cstdint>
#include <string>

#include "dynacopy/types.h"

namespace dynacopy {

/// Streaming xxHash64 (XXH64) with a caller-supplied seed.
///
/// The implementation is self-contained and endian-independent; it does not
/// require any external hashing library.
class XxHash64 {
public:
    explicit XxHash64(std::uint64_t seed = 0) { reset(seed); }

    void reset(std::uint64_t seed = 0);
    void update(const void* data, std::size_t size);
    std::uint64_t digest() const;

private:
    std::uint64_t seed_ = 0;
    std::uint64_t total_ = 0;
    std::uint64_t v1_ = 0;
    std::uint64_t v2_ = 0;
    std::uint64_t v3_ = 0;
    std::uint64_t v4_ = 0;
    unsigned char memory_[32]{};
    std::size_t memory_size_ = 0;
};

/// One-shot xxHash64 helper.
std::uint64_t xxh64(const void* data, std::size_t size, std::uint64_t seed = 0);

/// Hashes the contents of @p path. Returns false and fills @p err on failure.
bool hash_file(const std::string& path, std::uint64_t& hash, Error& err);

/// Hashes both files and compares the results. A mismatch is reported as an
/// IoError with both hashes in the message; the files are not modified.
bool verify_files(const std::string& source, const std::string& destination, Error& err);

}  // namespace dynacopy

#endif  // DYNACOPY_HASH_H
