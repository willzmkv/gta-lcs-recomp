#pragma once

#include <cstdint>

namespace lcs::input {

// War button bit positions (matching libGame.so Android gamepad table).
namespace war_btn {
inline constexpr uint32_t kCross     = 1u << 0;
inline constexpr uint32_t kCircle    = 1u << 1;
inline constexpr uint32_t kSquare    = 1u << 2;
inline constexpr uint32_t kTriangle  = 1u << 3;
inline constexpr uint32_t kL1        = 1u << 6;
inline constexpr uint32_t kR1        = 1u << 7;
inline constexpr uint32_t kDPadUp    = 1u << 8;
inline constexpr uint32_t kDPadDown  = 1u << 9;
inline constexpr uint32_t kDPadLeft  = 1u << 10;
inline constexpr uint32_t kDPadRight = 1u << 11;
inline constexpr uint32_t kL3        = 1u << 12;
inline constexpr uint32_t kR3        = 1u << 13;
} // namespace war_btn

struct PadRemapContext {
    bool in_menu = false;
    bool in_cutscene = false;
    bool in_vehicle = false;
    bool modern_layout = true;
};

struct PadRemapResult {
    uint32_t war_mask = 0;
    bool look_left = false;
    bool look_right = false;
    bool look_behind = false;
    bool crouch = false;
};

// Pure remapping of physical gamepad buttons for gameplay context.
// Menus and cutscenes pass raw buttons through unchanged.
inline PadRemapResult remap_physical_pad_mask(uint32_t war_mask, const PadRemapContext& ctx) {
    using namespace war_btn;
    PadRemapResult out{};
    if (!ctx.in_menu && !ctx.in_cutscene) {
        if (ctx.in_vehicle && ctx.modern_layout) {
            // GTA VI-adapted modern vehicle layout for LCS:
            // L1 / R1 look left / right (both: behind), D-pad left / right keep radio prev / next,
            // Cross (X / A) is handbrake (War R1), Square is stripped (L2/R2 brake/accelerate),
            // Circle (O / B) passes through untouched for drive-by fire.
            out.look_left = (war_mask & kL1) != 0;
            out.look_right = (war_mask & kR1) != 0;
            const bool cross = (war_mask & kCross) != 0;
            war_mask &= ~(kL1 | kR1 | kCross | kSquare);
            if (cross) war_mask |= kR1;
        }
        if (ctx.in_vehicle && (war_mask & kL3)) {
            // L3 is the horn (D-pad down in the game's table) and also triggers odd-job
            // sub-missions (CPad::GetOddJobTrigger reads L1). Applied after L1 look-left
            // sampling so pressing L3 never triggers look-left.
            war_mask = (war_mask & ~kL3) | kDPadDown | kL1;
        }
        if (!ctx.in_vehicle) { // L3 crouches (lcs_crouch.cpp)
            out.crouch = (war_mask & kL3) != 0;
            war_mask &= ~kL3;
        }
        // R3 looks behind on foot and in vehicles (lcs_free_aim's CPad::UpdatePads hook raises L2/R2).
        out.look_behind = (war_mask & kR3) != 0;
        war_mask &= ~kR3;
    }
    out.war_mask = war_mask;
    return out;
}

} // namespace lcs::input
