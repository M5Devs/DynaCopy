// Tests for AlignedBufferPool: alignment, reuse, RAII, move, concurrency.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <cstdint>
#include <thread>
#include <utility>
#include <vector>

#include "dynacopy/buffer_pool.h"
#include "test_support.h"

int main() {
    TEST_BEGIN("buffer_pool");

    {
        dynacopy::AlignedBufferPool pool(4096, 4);
        CHECK_EQ(pool.block_size(), 4096);
        CHECK_EQ(pool.capacity(), 4);
        CHECK_EQ(pool.available(), 4);

        std::vector<dynacopy::AlignedBufferPool::Block> blocks;
        for (int i = 0; i < 4; ++i) {
            blocks.push_back(pool.acquire());
            CHECK(static_cast<bool>(blocks.back()));
            CHECK_EQ(blocks.back().size(), 4096);
            const std::uintptr_t address =
                reinterpret_cast<std::uintptr_t>(blocks.back().data());
            CHECK_EQ(address % dynacopy::AlignedBufferPool::kAlignment, 0);
        }
        CHECK_EQ(pool.available(), 0);

        dynacopy::AlignedBufferPool::Block extra = pool.try_acquire();
        CHECK(!extra);

        blocks.clear();
        CHECK_EQ(pool.available(), 4);
    }

    {
        dynacopy::AlignedBufferPool pool(1, 1);
        CHECK_EQ(pool.block_size(), 4096);
    }
    {
        dynacopy::AlignedBufferPool pool(4097, 1);
        CHECK_EQ(pool.block_size(), 8192);
    }

    {
        dynacopy::AlignedBufferPool pool(8192, 1);
        dynacopy::AlignedBufferPool::Block first = pool.acquire();
        void* address = first.data();
        CHECK_EQ(pool.available(), 0);

        dynacopy::AlignedBufferPool::Block moved = std::move(first);
        CHECK(!first);
        CHECK(static_cast<bool>(moved));
        CHECK(moved.data() == address);

        moved.reset();
        CHECK_EQ(pool.available(), 1);
    }

    {
        dynacopy::AlignedBufferPool pool(4096, 2);
        std::atomic<int> errors{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&pool, &errors] {
                for (int i = 0; i < 2000; ++i) {
                    dynacopy::AlignedBufferPool::Block block = pool.acquire();
                    if (!block) {
                        errors.fetch_add(1);
                        continue;
                    }
                    char* bytes = static_cast<char*>(block.data());
                    bytes[0] = static_cast<char>(i);
                    bytes[block.size() - 1] = static_cast<char>(i);
                    if (reinterpret_cast<std::uintptr_t>(bytes) %
                            dynacopy::AlignedBufferPool::kAlignment !=
                        0) {
                        errors.fetch_add(1);
                    }
                }
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        CHECK_EQ(errors.load(), 0);
        CHECK_EQ(pool.available(), 2);
    }

    TEST_END("buffer_pool");
}
