// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/hash.h"

#include <cstdio>
#include <cstring>
#include <vector>

#include "dynacopy/platform.h"

namespace dynacopy {
namespace {

constexpr std::uint64_t kPrime1 = 0x9E3779B185EBCA87ULL;
constexpr std::uint64_t kPrime2 = 0xC2B2AE3D27D4EB4FULL;
constexpr std::uint64_t kPrime3 = 0x165667B19E3779F9ULL;
constexpr std::uint64_t kPrime4 = 0x85EBCA77C2B2AE63ULL;
constexpr std::uint64_t kPrime5 = 0x27D4EB2F165667C5ULL;

inline std::uint64_t rotate_left(std::uint64_t value, unsigned bits) {
    return (value << bits) | (value >> (64u - bits));
}

inline std::uint64_t read_u64(const unsigned char* data) {
    return static_cast<std::uint64_t>(data[0]) |
           (static_cast<std::uint64_t>(data[1]) << 8) |
           (static_cast<std::uint64_t>(data[2]) << 16) |
           (static_cast<std::uint64_t>(data[3]) << 24) |
           (static_cast<std::uint64_t>(data[4]) << 32) |
           (static_cast<std::uint64_t>(data[5]) << 40) |
           (static_cast<std::uint64_t>(data[6]) << 48) |
           (static_cast<std::uint64_t>(data[7]) << 56);
}

inline std::uint32_t read_u32(const unsigned char* data) {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           (static_cast<std::uint32_t>(data[2]) << 16) |
           (static_cast<std::uint32_t>(data[3]) << 24);
}

inline std::uint64_t round(std::uint64_t accumulator, std::uint64_t input) {
    accumulator += input * kPrime2;
    accumulator = rotate_left(accumulator, 31);
    accumulator *= kPrime1;
    return accumulator;
}

inline std::uint64_t merge_round(std::uint64_t accumulator, std::uint64_t value) {
    accumulator ^= round(0, value);
    accumulator = accumulator * kPrime1 + kPrime4;
    return accumulator;
}

inline std::uint64_t avalanche(std::uint64_t value) {
    value ^= value >> 33;
    value *= kPrime2;
    value ^= value >> 29;
    value *= kPrime3;
    value ^= value >> 32;
    return value;
}

void consume_stripe(std::uint64_t& v1, std::uint64_t& v2, std::uint64_t& v3,
                    std::uint64_t& v4, const unsigned char* data) {
    v1 = round(v1, read_u64(data));
    v2 = round(v2, read_u64(data + 8));
    v3 = round(v3, read_u64(data + 16));
    v4 = round(v4, read_u64(data + 24));
}

}  // namespace

void XxHash64::reset(std::uint64_t seed) {
    seed_ = seed;
    total_ = 0;
    v1_ = seed + kPrime1 + kPrime2;
    v2_ = seed + kPrime2;
    v3_ = seed;
    v4_ = seed - kPrime1;
    memory_size_ = 0;
}

void XxHash64::update(const void* data, std::size_t size) {
    if (size == 0) {
        return;
    }
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    total_ += static_cast<std::uint64_t>(size);

    if (memory_size_ + size < sizeof(memory_)) {
        std::memcpy(memory_ + memory_size_, bytes, size);
        memory_size_ += size;
        return;
    }

    if (memory_size_ != 0) {
        const std::size_t fill = sizeof(memory_) - memory_size_;
        std::memcpy(memory_ + memory_size_, bytes, fill);
        consume_stripe(v1_, v2_, v3_, v4_, memory_);
        bytes += fill;
        size -= fill;
        memory_size_ = 0;
    }

    while (size >= sizeof(memory_)) {
        consume_stripe(v1_, v2_, v3_, v4_, bytes);
        bytes += sizeof(memory_);
        size -= sizeof(memory_);
    }

    if (size != 0) {
        std::memcpy(memory_, bytes, size);
        memory_size_ = size;
    }
}

std::uint64_t XxHash64::digest() const {
    std::uint64_t hash;
    if (total_ >= 32) {
        hash = rotate_left(v1_, 1) + rotate_left(v2_, 7) + rotate_left(v3_, 12) +
               rotate_left(v4_, 18);
        hash = merge_round(hash, v1_);
        hash = merge_round(hash, v2_);
        hash = merge_round(hash, v3_);
        hash = merge_round(hash, v4_);
    } else {
        hash = seed_ + kPrime5;
    }
    hash += total_;

    const unsigned char* bytes = memory_;
    std::size_t remaining = memory_size_;
    while (remaining >= 8) {
        hash ^= round(0, read_u64(bytes));
        hash = rotate_left(hash, 27) * kPrime1 + kPrime4;
        bytes += 8;
        remaining -= 8;
    }
    if (remaining >= 4) {
        hash ^= static_cast<std::uint64_t>(read_u32(bytes)) * kPrime1;
        hash = rotate_left(hash, 23) * kPrime2 + kPrime3;
        bytes += 4;
        remaining -= 4;
    }
    while (remaining != 0) {
        hash ^= static_cast<std::uint64_t>(*bytes) * kPrime5;
        hash = rotate_left(hash, 11) * kPrime1;
        ++bytes;
        --remaining;
    }
    return avalanche(hash);
}

std::uint64_t xxh64(const void* data, std::size_t size, std::uint64_t seed) {
    XxHash64 hasher(seed);
    hasher.update(data, size);
    return hasher.digest();
}

bool hash_file(const std::string& path, std::uint64_t& hash, Error& err) {
    err.clear();
    pal::FileHandle file = pal::open_file(path, pal::OpenMode::Read, err);
    if (!file.valid()) {
        return false;
    }

    XxHash64 hasher;
    std::vector<unsigned char> buffer(64 * 1024);
    for (;;) {
        const std::int64_t got = file.read(buffer.data(), buffer.size(), err);
        if (got < 0) {
            return false;
        }
        if (got == 0) {
            break;
        }
        hasher.update(buffer.data(), static_cast<std::size_t>(got));
    }
    hash = hasher.digest();
    err.clear();
    return true;
}

bool verify_files(const std::string& source, const std::string& destination, Error& err) {
    err.clear();
    std::uint64_t source_hash = 0;
    std::uint64_t destination_hash = 0;
    if (!hash_file(source, source_hash, err)) {
        return false;
    }
    if (!hash_file(destination, destination_hash, err)) {
        return false;
    }
    if (source_hash != destination_hash) {
        char message[256];
        std::snprintf(message, sizeof(message),
                      "xxHash64 mismatch: source=0x%016llx destination=0x%016llx",
                      static_cast<unsigned long long>(source_hash),
                      static_cast<unsigned long long>(destination_hash));
        err.code = ErrorCode::IoError;
        err.message = message;
        return false;
    }
    return true;
}

}  // namespace dynacopy
