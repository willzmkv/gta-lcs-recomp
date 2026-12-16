#include "test_harness.h"
#include "game/fixed_rate_30hz.h"

#include <array>
#include <cstring>

using lcs::game::FixedRate30HzClock;
using lcs::game::kCounterMask30Hz;
using lcs::game::kTickBit30Hz;
using lcs::game::encode_arm64_b;
using lcs::game::emit_30hz_site_stub;

LCS_TEST(clock_produces_30_ticks_per_second_across_framerates) {
    // Test 30, 60, 120, 144, 240 FPS over 10 seconds -> 300 ticks each, zero phase aliasing on (T & 3).
    for (int fps : {30, 60, 120, 144, 240}) {
        FixedRate30HzClock clk;
        const int64_t dt_us = 1000000 / fps;
        int ticks = 0;
        std::array<int, 4> phase_hits{};
        for (int f = 0; f < fps * 10; ++f) {
            const uint32_t w = clk.step(dt_us);
            if (w & kTickBit30Hz) {
                ++ticks;
                phase_hits[(w & kCounterMask30Hz) & 3u]++;
            }
        }
        EXPECT_TRUE(ticks >= 298 && ticks <= 302);
        // Every mod-4 phase must be hit nearly identically (no aliasing at 120/144 Hz).
        for (int p = 0; p < 4; ++p) {
            EXPECT_TRUE(phase_hits[p] >= 74 && phase_hits[p] <= 76);
        }
    }
}

LCS_TEST(clock_clamps_long_stall_to_single_tick) {
    for (int64_t stall_us : {210000LL, 500000LL}) {
        FixedRate30HzClock clk;
        const uint32_t w1 = clk.step(stall_us); // > 200 ms stall
        EXPECT_TRUE((w1 & kTickBit30Hz) != 0);
        // Next frame 8 ms later (120 FPS) should NOT fire another burst tick.
        const uint32_t w2 = clk.step(8333);
        EXPECT_FALSE((w2 & kTickBit30Hz) != 0);
    }
}

LCS_TEST(encode_arm64_b_checks_range_and_alignment) {
    auto fwd = encode_arm64_b(0x100000ULL, 0x100010ULL);
    EXPECT_TRUE(fwd.has_value());
    EXPECT_EQ(*fwd, 0x14000004u); // b +16

    auto bwd = encode_arm64_b(0x100010ULL, 0x100000ULL);
    EXPECT_TRUE(bwd.has_value());
    EXPECT_EQ(*bwd, 0x17fffffcu); // b -16

    EXPECT_FALSE(encode_arm64_b(0x100000ULL, 0x100002ULL).has_value()); // unaligned
    EXPECT_FALSE(encode_arm64_b(0x100000ULL, 0x100000ULL + (128ULL << 20)).has_value()); // out of range
}

LCS_TEST(emit_periodic_and_counter_only_stubs) {
    uint32_t words[8]{};
    const uint64_t stub_va = 0x11000000ULL;
    const uint64_t load_va = 0x103b5304ULL;
    const uint64_t skip_va = 0x103b53e0ULL;
    const uint64_t tick_va = 0x7ff700001234ULL;

    EXPECT_TRUE(emit_30hz_site_stub(stub_va, load_va, skip_va, tick_va, /*reg=*/8, /*is_byte=*/false, words));
    EXPECT_EQ(words[0], 0x580000c8u); // ldr x8, #0x18
    EXPECT_EQ(words[1], 0xb9400108u); // ldr w8, [x8]
    EXPECT_EQ(words[2], 0x36f80068u); // tbz w8, #31, #0x14
    EXPECT_EQ(words[3], 0x12007908u); // and w8, w8, #0x7fffffff
    EXPECT_EQ(words[4], *encode_arm64_b(stub_va + 0x10, load_va + 4));
    EXPECT_EQ(words[5], *encode_arm64_b(stub_va + 0x14, skip_va));
    uint64_t stored_va = 0;
    std::memcpy(&stored_va, &words[6], sizeof(stored_va));
    EXPECT_EQ(stored_va, tick_va);

    // Byte counter-only site (reg=9, skip_va=0)
    EXPECT_TRUE(emit_30hz_site_stub(stub_va, load_va, 0, tick_va, /*reg=*/9, /*is_byte=*/true, words));
    EXPECT_EQ(words[0], 0x580000c9u); // ldr x9, #0x18
    EXPECT_EQ(words[1], 0xb9400129u); // ldr w9, [x9]
    EXPECT_EQ(words[2], 0x12001d29u); // and w9, w9, #0xff
    EXPECT_EQ(words[3], *encode_arm64_b(stub_va + 0x0c, load_va + 4));
    EXPECT_EQ(words[4], 0xd503201fu); // nop

    // Batch 2 periodic site on reg=10 (CFerry::ProcessControl)
    EXPECT_TRUE(emit_30hz_site_stub(stub_va, load_va, skip_va, tick_va, /*reg=*/10, /*is_byte=*/false, words));
    EXPECT_EQ(words[0], 0x580000cau); // ldr x10, #0x18
    EXPECT_EQ(words[1], 0xb940014au); // ldr w10, [x10]
    EXPECT_EQ(words[2], 0x36f8006au); // tbz w10, #31, #0x14
    EXPECT_EQ(words[3], 0x1200794au); // and w10, w10, #0x7fffffff
}

LCS_TEST(scripts_30hz_gate_respects_opt_in_and_tick_bit) {
    using lcs::game::should_run_30hz_scripts;
    // Disabled (default): always runs scripts every frame
    EXPECT_TRUE(should_run_30hz_scripts(0u, false));
    EXPECT_TRUE(should_run_30hz_scripts(kTickBit30Hz | 5u, false));
    // Opt-in enabled: runs only on 30 Hz tick frames
    EXPECT_FALSE(should_run_30hz_scripts(5u, true));
    EXPECT_TRUE(should_run_30hz_scripts(kTickBit30Hz | 5u, true));
}

int main() {
    return ::lcs::test::run_all();
}
