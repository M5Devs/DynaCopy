// DynaCopy - ultra-fast cross-platform file copy engine
// Copyright (C) 2026 DynaCopy contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Aligned, reusable buffer pool.
//
// Blocks are allocated once, aligned to the filesystem page/sector size
// (4096 bytes), and recycled. Keeping buffers page-aligned today means the
// future Direct I/O (O_DIRECT / FILE_FLAG_NO_BUFFERING) milestone can reuse
// this exact pool without reworking memory management.

#ifndef DYNACOPY_BUFFER_POOL_H
#define DYNACOPY_BUFFER_POOL_H

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace dynacopy {

class AlignedBufferPool {
public:
    /// Alignment for every block. 4096 covers the common page size and the
    /// physical sector size of virtually all modern storage.
    static constexpr std::size_t kAlignment = 4096;

    /// RAII lease on one pool block. The block is returned to the pool when
    /// this object is destroyed or reset(). Move-only.
    ///
    /// Lifetime: a Block must not outlive the AlignedBufferPool that produced
    /// it. Pools are expected to live for the duration of a copy operation.
    class Block {
    public:
        Block() = default;
        ~Block();

        Block(Block&& other) noexcept;
        Block& operator=(Block&& other) noexcept;
        Block(const Block&) = delete;
        Block& operator=(const Block&) = delete;

        void* data() const;
        std::size_t size() const;
        explicit operator bool() const { return pool_ != nullptr; }

        /// Returns the block to the pool early.
        void reset();

    private:
        friend class AlignedBufferPool;
        Block(AlignedBufferPool* pool, std::size_t index) : pool_(pool), index_(index) {}

        AlignedBufferPool* pool_ = nullptr;
        std::size_t index_ = 0;
    };

    /// Allocates @p block_count blocks of @p block_size bytes each. The size
    /// is rounded up to a multiple of kAlignment (minimum one page).
    AlignedBufferPool(std::size_t block_size, std::size_t block_count);
    ~AlignedBufferPool();

    AlignedBufferPool(const AlignedBufferPool&) = delete;
    AlignedBufferPool& operator=(const AlignedBufferPool&) = delete;

    /// Blocks until a block is available, then hands out a lease.
    Block acquire();

    /// Non-blocking variant. Returns an empty Block if none are free.
    Block try_acquire();

    std::size_t block_size() const { return block_size_; }
    std::size_t capacity() const { return blocks_.size(); }
    std::size_t available() const;

private:
    friend class Block;
    void release(std::size_t index);

    std::vector<void*> blocks_;
    std::vector<std::size_t> free_indices_;
    mutable std::mutex mutex_;
    std::condition_variable available_cv_;
    std::size_t block_size_ = 0;
    bool shutting_down_ = false;
};

}  // namespace dynacopy

#endif  // DYNACOPY_BUFFER_POOL_H
