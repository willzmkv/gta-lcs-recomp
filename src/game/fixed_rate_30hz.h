#pragma once

#include <cstdint>
#include <cstring>
#include <optional>

namespace lcs::game {

inline constexpr uint32_t kTickBit30Hz = 0x80000000u;
inline constexpr uint32_t kCounterMask30Hz = 0x7fffffffu;
inline constexpr int64_t kStep30HzUs = 33333;    // 1/30 s in microseconds
inline constexpr int64_t kMaxStallUs = 200000;   // clamp stalls > 200 ms to a single tick

// Fixed 30 Hz accumulator: produces at most one tick per frame, incrementing the
// 31-bit counter once per tick so `(T & M) == K` has zero phase aliasing at any FPS.
class FixedRate30HzClock {
public:
    uint32_t step(int64_t dt_us) {
        if (dt_us > 0) {
            m_accum_us += dt_us;
        }
        if (m_accum_us >= kStep30HzUs) {
            if (m_accum_us > kMaxStallUs) {
                m_accum_us = 0;
            } else {
                m_accum_us -= kStep30HzUs;
            }
            m_counter = (m_counter + 1u) & kCounterMask30Hz;
            m_word = kTickBit30Hz | m_counter;
        } else {
            m_word = m_counter;
        }
        return m_word;
    }

    uint32_t current_word() const { return m_word; }

private:
    int64_t m_accum_us = 0;
    uint32_t m_counter = 0;
    uint32_t m_word = 0;
};

// Encodes an unconditional ARM64 PC-relative branch `b to_va` at `from_va`.
// Returns std::nullopt if unaligned or outside +-128 MB.
inline std::optional<uint32_t> encode_arm64_b(uint64_t from_va, uint64_t to_va) {
    if ((from_va & 3ULL) != 0 || (to_va & 3ULL) != 0) return std::nullopt;
    const int64_t diff = static_cast<int64_t>(to_va) - static_cast<int64_t>(from_va);
    constexpr int64_t kMinDiff = -(1LL << 27);       // -128 MB
    constexpr int64_t kMaxDiff = (1LL << 27) - 4LL;  // +128 MB - 4
    if (diff < kMinDiff || diff > kMaxDiff) return std::nullopt;
    const uint32_t imm26 = static_cast<uint32_t>((diff >> 2) & 0x03ffffffLL);
    return 0x14000000u | imm26;
}

// Emits a 32-byte (8 x uint32_t) ARM64 stub for a CTimer::m_FrameCounter read site.
// Uses ONLY register xN (the destination of the replaced ldr/ldrb) and preserves NZCV flags.
//   skip_va != 0: periodic site (skips to skip_va on non-tick frames; loads T on tick frames).
//   skip_va == 0: counter-only site (always loads T without gating).
inline bool emit_30hz_site_stub(uint64_t stub_va,
                                uint64_t load_va,
                                uint64_t skip_va,
                                uint64_t tick_word_va,
                                uint8_t reg,
                                bool is_byte,
                                uint32_t out_words[8]) {
    if (reg >= 31 || (stub_va & 7ULL) != 0) return false;
    const uint32_t r = static_cast<uint32_t>(reg);
    const uint32_t and_mask = is_byte ? (0x12001c00u | (r << 5) | r)   // and wN, wN, #0xff
                                      : (0x12007800u | (r << 5) | r);  // and wN, wN, #0x7fffffff

    out_words[0] = 0x580000c0u | r;                 // 0x00: ldr xN, #0x18 (tick_word_va)
    out_words[1] = 0xb9400000u | (r << 5) | r;      // 0x04: ldr wN, [xN]

    if (skip_va != 0) {
        const auto b_cont = encode_arm64_b(stub_va + 0x10, load_va + 4);
        const auto b_skip = encode_arm64_b(stub_va + 0x14, skip_va);
        if (!b_cont || !b_skip) return false;
        out_words[2] = 0x36f80060u | r;             // 0x08: tbz wN, #31, #0x14
        out_words[3] = and_mask;                    // 0x0c: and wN, wN, #mask
        out_words[4] = *b_cont;                     // 0x10: b load_va + 4
        out_words[5] = *b_skip;                     // 0x14: b skip_va
    } else {
        const auto b_cont = encode_arm64_b(stub_va + 0x0c, load_va + 4);
        if (!b_cont) return false;
        out_words[2] = and_mask;                    // 0x08: and wN, wN, #mask
        out_words[3] = *b_cont;                     // 0x0c: b load_va + 4
        out_words[4] = 0xd503201fu;                 // 0x10: nop
        out_words[5] = 0xd503201fu;                 // 0x14: nop
    }

    std::memcpy(&out_words[6], &tick_word_va, sizeof(tick_word_va)); // 0x18: uint64_t tick_word_va
    return true;
}

// Returns true when CTheScripts::Process should run on this frame.
// When opt-in 30 Hz gating is disabled (default), runs every frame.
inline bool should_run_30hz_scripts(uint32_t tick_word, bool opt_in_enabled) {
    return !opt_in_enabled || ((tick_word & kTickBit30Hz) != 0);
}

} // namespace lcs::game
