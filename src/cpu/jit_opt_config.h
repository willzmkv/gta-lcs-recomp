#pragma once

#include <cstdint>

namespace lcs::cpu {

// Mirrors Dynarmic::OptimizationFlag bit values without pulling Dynarmic headers into unit tests.
// Verified with static_assert against Dynarmic::OptimizationFlag in dynarmic_core.cpp.
namespace jit_opt_bits {
inline constexpr uint32_t kAllSafe                    = 0x0000FFFFu;
inline constexpr uint32_t kUnsafeUnfuseFMA            = 0x00010000u;
inline constexpr uint32_t kUnsafeReducedErrorFP       = 0x00020000u;
inline constexpr uint32_t kUnsafeInaccurateNaN        = 0x00040000u;
inline constexpr uint32_t kUnsafeIgnoreStandardFPCR   = 0x00080000u;
inline constexpr uint32_t kUnsafeIgnoreGlobalMonitor  = 0x00100000u;
} // namespace jit_opt_bits

// Resolves Dynarmic optimization flags from LCS_JIT_FASTFP:
//   "0"             -> all_safe_optimizations only
//   unset / nonzero -> all_safe_optimizations + fast-FP (ReducedErrorFP | InaccurateNaN | IgnoreStandardFPCR)
// Never disables the global exclusive monitor (needed for cUmdThread) or unfuses hardware FMA.
inline uint32_t resolve_jit_opt_flags(const char* env_val) {
    using namespace jit_opt_bits;
    if (env_val && env_val[0] == '0' && env_val[1] == '\0') {
        return kAllSafe;
    }
    return kAllSafe | kUnsafeReducedErrorFP | kUnsafeInaccurateNaN | kUnsafeIgnoreStandardFPCR;
}

} // namespace lcs::cpu
