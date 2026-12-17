#include "test_harness.h"
#include "cpu/jit_opt_config.h"

using namespace lcs::cpu;
using namespace lcs::cpu::jit_opt_bits;

LCS_TEST(default_enables_fast_fp_without_monitor_or_unfuse_fma) {
    const uint32_t expected = kAllSafe | kUnsafeReducedErrorFP | kUnsafeInaccurateNaN | kUnsafeIgnoreStandardFPCR;
    EXPECT_EQ(resolve_jit_opt_flags(nullptr), expected);
    EXPECT_EQ(resolve_jit_opt_flags(""), expected);
    EXPECT_EQ(resolve_jit_opt_flags("1"), expected);
    EXPECT_EQ(resolve_jit_opt_flags(nullptr) & kUnsafeIgnoreGlobalMonitor, 0u);
    EXPECT_EQ(resolve_jit_opt_flags(nullptr) & kUnsafeUnfuseFMA, 0u);
}

LCS_TEST(zero_falls_back_to_safe_optimizations_only) {
    EXPECT_EQ(resolve_jit_opt_flags("0"), kAllSafe);
}

int main() {
    return ::lcs::test::run_all();
}
