#include "test_harness.h"
#include "graphics/range_allocator.h"

#include <cstdint>
#include <vector>

using lcs::graphics::RangeAllocator;
constexpr size_t G = RangeAllocator::kGranularity;

LCS_TEST(takes_the_smallest_hole_that_fits) {
    RangeAllocator a(16 * G);
    const size_t big = a.allocate(4 * G), wall = a.allocate(1), small = a.allocate(2 * G), wall2 = a.allocate(G);
    EXPECT_EQ(big, size_t{0});
    EXPECT_EQ(wall, 4 * G);
    EXPECT_EQ(small, 5 * G);
    EXPECT_EQ(wall2, 7 * G);
    a.release(big, 4 * G);
    a.release(small, 2 * G);
    EXPECT_EQ(a.allocate(2 * G - 3), small);
    EXPECT_EQ(a.allocate(3 * G), big);
}

LCS_TEST(refuses_what_does_not_fit) {
    RangeAllocator a(2 * G);
    EXPECT_EQ(a.allocate(0), RangeAllocator::kNone);
    EXPECT_EQ(a.allocate(2 * G + 1), RangeAllocator::kNone);
    EXPECT_EQ(a.allocate(G + 1), size_t{0});
    EXPECT_EQ(a.allocate(1), RangeAllocator::kNone);
    a.release(0, G + 1);
    EXPECT_EQ(a.allocate(2 * G), size_t{0});
}

LCS_TEST(random_use_never_overlaps_and_all_comes_back) {
    RangeAllocator a(1024 * G);
    struct Range { size_t offset, bytes; };
    std::vector<Range> live;
    std::vector<uint8_t> taken(1024, 0);
    uint32_t seed = 12345;
    auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
    auto mark = [&](const Range& r, uint8_t v) {
        bool ok = r.offset % G == 0 && r.offset + r.bytes <= a.capacity();
        for (size_t p = r.offset / G; ok && p * G < r.offset + r.bytes; ++p) {
            ok = taken[p] != v;
            taken[p] = v;
        }
        return ok;
    };
    bool ok = true;
    for (int i = 0; i < 20000; ++i) {
        if (rnd(5) < 3 || live.empty()) {
            const size_t bytes = 1 + rnd(20 * static_cast<uint32_t>(G));
            const size_t offset = a.allocate(bytes);
            if (offset == RangeAllocator::kNone) continue;
            live.push_back({offset, bytes});
            ok = ok && mark(live.back(), 1);
        } else {
            const size_t k = rnd(static_cast<uint32_t>(live.size()));
            ok = ok && mark(live[k], 0);
            a.release(live[k].offset, live[k].bytes);
            live[k] = live.back();
            live.pop_back();
        }
    }
    EXPECT_TRUE(ok);
    for (const Range& r : live) a.release(r.offset, r.bytes);
    EXPECT_EQ(a.used(), size_t{0});
    EXPECT_EQ(a.holes(), size_t{1});
    EXPECT_EQ(a.allocate(1024 * G), size_t{0});
}

int main() {
    return ::lcs::test::run_all();
}
