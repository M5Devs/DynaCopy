// DynaCopy - ultra-fast cross-platform file copy engine
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/buffer_pool.h"

#include <cstdlib>
#include <new>

#if defined(_WIN32)
#include <malloc.h>
#endif

namespace dynacopy {
namespace {

void* allocate_aligned(std::size_t size) {
#if defined(_WIN32)
    return _aligned_malloc(size, AlignedBufferPool::kAlignment);
#else
    void* ptr = nullptr;
    if (::posix_memalign(&ptr, AlignedBufferPool::kAlignment, size) != 0) {
        return nullptr;
    }
    return ptr;
#endif
}

void free_aligned(void* ptr) {
#if defined(_WIN32)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

}  // namespace

// --- Block -----------------------------------------------------------------

AlignedBufferPool::Block::~Block() { reset(); }

AlignedBufferPool::Block::Block(Block&& other) noexcept
    : pool_(other.pool_), index_(other.index_) {
    other.pool_ = nullptr;
}

AlignedBufferPool::Block& AlignedBufferPool::Block::operator=(Block&& other) noexcept {
    if (this != &other) {
        reset();
        pool_ = other.pool_;
        index_ = other.index_;
        other.pool_ = nullptr;
    }
    return *this;
}

void* AlignedBufferPool::Block::data() const {
    return pool_ != nullptr ? pool_->blocks_[index_] : nullptr;
}

std::size_t AlignedBufferPool::Block::size() const {
    return pool_ != nullptr ? pool_->block_size_ : 0;
}

void AlignedBufferPool::Block::reset() {
    if (pool_ != nullptr) {
        pool_->release(index_);
        pool_ = nullptr;
    }
}

// --- AlignedBufferPool -----------------------------------------------------

AlignedBufferPool::AlignedBufferPool(std::size_t block_size, std::size_t block_count) {
    const std::size_t alignment = kAlignment;
    if (block_size < alignment) {
        block_size = alignment;
    } else {
        const std::size_t remainder = block_size % alignment;
        if (remainder != 0) {
            block_size += alignment - remainder;
        }
    }
    if (block_count == 0) {
        block_count = 1;
    }

    blocks_.reserve(block_count);
    free_indices_.reserve(block_count);
    block_size_ = block_size;

    for (std::size_t i = 0; i < block_count; ++i) {
        void* memory = allocate_aligned(block_size);
        if (memory == nullptr) {
            for (void* existing : blocks_) {
                free_aligned(existing);
            }
            blocks_.clear();
            throw std::bad_alloc();
        }
        blocks_.push_back(memory);
        free_indices_.push_back(i);
    }
}

AlignedBufferPool::~AlignedBufferPool() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutting_down_ = true;
    }
    available_cv_.notify_all();
    for (void* block : blocks_) {
        free_aligned(block);
    }
    blocks_.clear();
}

AlignedBufferPool::Block AlignedBufferPool::acquire() {
    std::unique_lock<std::mutex> lock(mutex_);
    available_cv_.wait(lock, [this] { return shutting_down_ || !free_indices_.empty(); });
    if (shutting_down_ || free_indices_.empty()) {
        return Block();
    }
    const std::size_t index = free_indices_.back();
    free_indices_.pop_back();
    return Block(this, index);
}

AlignedBufferPool::Block AlignedBufferPool::try_acquire() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutting_down_ || free_indices_.empty()) {
        return Block();
    }
    const std::size_t index = free_indices_.back();
    free_indices_.pop_back();
    return Block(this, index);
}

std::size_t AlignedBufferPool::available() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return free_indices_.size();
}

void AlignedBufferPool::release(std::size_t index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutting_down_) {
        return;
    }
    free_indices_.push_back(index);
    available_cv_.notify_one();
}

}  // namespace dynacopy
