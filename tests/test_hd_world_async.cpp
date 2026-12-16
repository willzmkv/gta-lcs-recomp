#include "test_harness.h"
#include "game/hd_world_async.h"

#include <atomic>
#include <chrono>
#include <thread>

using lcs::game::HdCellReadRequest;
using lcs::game::HdCellReadResult;
using lcs::game::HdWorldAsyncReader;
using lcs::game::is_game_hour_in_range;

LCS_TEST(game_hour_in_range_handles_normal_and_midnight_wrap) {
    // Daytime range [8, 18)
    EXPECT_FALSE(is_game_hour_in_range(7, 8, 18));
    EXPECT_TRUE(is_game_hour_in_range(8, 8, 18));
    EXPECT_TRUE(is_game_hour_in_range(17, 8, 18));
    EXPECT_FALSE(is_game_hour_in_range(18, 8, 18));

    // Night wrap-around [20, 6)
    EXPECT_FALSE(is_game_hour_in_range(19, 20, 6));
    EXPECT_TRUE(is_game_hour_in_range(20, 20, 6));
    EXPECT_TRUE(is_game_hour_in_range(0, 20, 6));
    EXPECT_TRUE(is_game_hour_in_range(5, 20, 6));
    EXPECT_FALSE(is_game_hour_in_range(6, 20, 6));
}

LCS_TEST(async_reader_delivers_payload_and_deduplicates_inflight) {
    std::atomic<int> calls{0};
    HdWorldAsyncReader reader([&](const HdCellReadRequest& req, std::vector<uint8_t>& out) -> bool {
        calls.fetch_add(1, std::memory_order_relaxed);
        out.assign(req.payload_size, static_cast<uint8_t>(req.key & 0xffu));
        return true;
    });

    const HdCellReadRequest req{.key = 42, .generation = 1, .file_offset = 0, .payload_size = 16};
    reader.set_generation(1);
    EXPECT_TRUE(reader.enqueue(req));
    // Duplicate key in same generation must be ignored while in-flight / ready.
    EXPECT_FALSE(reader.enqueue(req));

    HdCellReadResult res{};
    bool got = false;
    for (int i = 0; i < 200; ++i) {
        if (reader.try_pop_ready(1, res)) {
            got = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(got);
    EXPECT_TRUE(res.ok);
    EXPECT_EQ(res.key, 42ULL);
    EXPECT_EQ(res.bytes.size(), static_cast<size_t>(16));
    EXPECT_EQ(static_cast<int>(res.bytes[0]), 42);
    EXPECT_EQ(calls.load(), 1);
}

LCS_TEST(async_reader_discards_stale_generation_on_level_change) {
    HdWorldAsyncReader reader([](const HdCellReadRequest& req, std::vector<uint8_t>& out) -> bool {
        out.assign(req.payload_size, 0xAB);
        return true;
    });

    reader.set_generation(1);
    EXPECT_TRUE(reader.enqueue(HdCellReadRequest{.key = 10, .generation = 1, .file_offset = 0, .payload_size = 8}));
    // Simulate island switch -> generation bumps to 2
    reader.set_generation(2);
    EXPECT_TRUE(reader.enqueue(HdCellReadRequest{.key = 20, .generation = 2, .file_offset = 0, .payload_size = 8}));

    HdCellReadResult res{};
    bool got = false;
    for (int i = 0; i < 200; ++i) {
        if (reader.try_pop_ready(2, res)) {
            got = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(got);
    EXPECT_EQ(res.key, 20ULL);
    EXPECT_EQ(res.generation, 2ULL);
    // Queue must not leak stale gen-1 result
    EXPECT_FALSE(reader.try_pop_ready(2, res));
}

int main() {
    return ::lcs::test::run_all();
}
