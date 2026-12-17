#include "test_harness.h"
#include "graphics/async_resource_releaser.h"

#include <atomic>
#include <thread>
#include <vector>

using lcs::graphics::AsyncResourceReleaser;
using lcs::graphics::async_vram_free_enabled;

LCS_TEST(env_flag_defaults_on_and_zero_disables) {
    EXPECT_TRUE(async_vram_free_enabled(nullptr));
    EXPECT_TRUE(async_vram_free_enabled(""));
    EXPECT_TRUE(async_vram_free_enabled("1"));
    EXPECT_FALSE(async_vram_free_enabled("0"));
}

LCS_TEST(releases_all_batches_on_worker_thread_and_drains) {
    const auto main_tid = std::this_thread::get_id();
    std::atomic<int> sum{0};
    std::atomic<int> on_worker{0};

    AsyncResourceReleaser<int> releaser([&](int&& v) {
        if (std::this_thread::get_id() != main_tid) {
            on_worker.fetch_add(1, std::memory_order_relaxed);
        }
        sum.fetch_add(v, std::memory_order_relaxed);
    });

    std::vector<int> b1 = {1, 2, 3, 4};
    std::vector<int> b2 = {10, 20, 30};
    releaser.enqueue_batch(std::move(b1));
    releaser.enqueue_batch(std::move(b2));
    releaser.drain();

    EXPECT_EQ(sum.load(), 70);
    EXPECT_EQ(on_worker.load(), 7);
    EXPECT_EQ(releaser.released_count(), static_cast<size_t>(7));
}

LCS_TEST(destructor_drains_remaining_items_without_leaking) {
    std::atomic<int> count{0};
    {
        AsyncResourceReleaser<int> releaser([&](int&&) {
            count.fetch_add(1, std::memory_order_relaxed);
        });
        std::vector<int> batch(100, 1);
        releaser.enqueue_batch(std::move(batch));
    }
    EXPECT_EQ(count.load(), 100);
}

int main() {
    return ::lcs::test::run_all();
}
