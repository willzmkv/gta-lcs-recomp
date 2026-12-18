#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace lcs::input {

// Matches GTA VI / Clancy DualSense settings.
enum class DualSenseTriggerStrength : int {
    Off    = 0,
    Weak   = 1,
    Medium = 2,
    Strong = 3,
};

enum class DualSenseLightbarMode : int {
    Dynamic = 0,
    Static  = 1,
    Off     = 2,
};

enum class DualSenseTriggerMode : uint8_t {
    Off        = 0x05,
    Continuous = 0x01, // [mode, start_pos, force]
    Section    = 0x02, // [mode, start_pos, end_pos, force]
    Vibration  = 0x06, // [mode, start_pos, amplitude, frequency_hz]
};

struct DualSenseTriggerEffect {
    DualSenseTriggerMode mode = DualSenseTriggerMode::Off;
    uint8_t start_pos = 0;     // 0..255
    uint8_t end_pos   = 0;     // 0..255 (Section mode)
    uint8_t force     = 0;     // 0..255 (Continuous/Section force, or Vibration amplitude)
    uint8_t frequency = 0;     // Hz (Vibration mode)

    static constexpr DualSenseTriggerEffect off() {
        return {};
    }
    static constexpr DualSenseTriggerEffect continuous(uint8_t start, uint8_t force_val) {
        return {DualSenseTriggerMode::Continuous, start, 0, force_val, 0};
    }
    static constexpr DualSenseTriggerEffect section(uint8_t start, uint8_t end, uint8_t force_val) {
        return {DualSenseTriggerMode::Section, start, end, force_val, 0};
    }
    static constexpr DualSenseTriggerEffect vibration(uint8_t start, uint8_t amp, uint8_t freq_hz) {
        return {DualSenseTriggerMode::Vibration, start, 0, amp, freq_hz};
    }

    bool operator==(const DualSenseTriggerEffect& o) const = default;
};

struct DualSenseRGB {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    bool operator==(const DualSenseRGB& o) const = default;
};

struct DualSenseTelemetry {
    bool in_menu = true;
    bool in_gameplay = false;
    bool in_vehicle = false;
    int wanted_level = 0;         // 0..6
    float health = 100.0f;        // 0..100+
    int weapon_slot = 0;          // 0=fists, 1=melee, 2=thrown, 3=handgun, 4=shotgun, 5=smg, 6=rifle, 7=heavy, 8=sniper
    float vehicle_speed_kmh = 0.0f;
    float lt = 0.0f;              // 0..1
    float rt = 0.0f;              // 0..1
    float damage_flash_sec = 0.0f;
    float dt_sec = 1.0f / 60.0f;
};

inline float trigger_strength_scale(DualSenseTriggerStrength s) {
    switch (s) {
        case DualSenseTriggerStrength::Off:    return 0.0f;
        case DualSenseTriggerStrength::Weak:   return 0.40f;
        case DualSenseTriggerStrength::Medium: return 0.70f;
        case DualSenseTriggerStrength::Strong: return 1.00f;
        default:                               return 1.00f;
    }
}

inline DualSenseTriggerEffect scale_trigger_effect(const DualSenseTriggerEffect& fx,
                                                   DualSenseTriggerStrength strength) {
    const float sc = trigger_strength_scale(strength);
    if (fx.mode == DualSenseTriggerMode::Off || sc <= 0.0f) {
        return DualSenseTriggerEffect::off();
    }
    DualSenseTriggerEffect out = fx;
    const int scaled_force = static_cast<int>(std::lround(static_cast<float>(fx.force) * sc));
    out.force = static_cast<uint8_t>(std::clamp(scaled_force, 1, 255));
    return out;
}

// Encodes one 11-byte Sony DualSense trigger effect block (left or right).
inline void encode_ds5_trigger_block(const DualSenseTriggerEffect& fx, uint8_t out[11]) {
    for (int i = 0; i < 11; ++i) out[i] = 0;
    out[0] = static_cast<uint8_t>(fx.mode);
    switch (fx.mode) {
        case DualSenseTriggerMode::Off:
            break;
        case DualSenseTriggerMode::Continuous:
            out[1] = fx.start_pos;
            out[2] = fx.force;
            break;
        case DualSenseTriggerMode::Section:
            out[1] = fx.start_pos;
            out[2] = fx.end_pos;
            out[3] = fx.force;
            break;
        case DualSenseTriggerMode::Vibration:
            out[1] = fx.start_pos;
            out[2] = fx.force;
            out[3] = fx.frequency;
            break;
    }
}

// Builds the exact 47-byte SDL3 DS5EffectsState_t payload for SDL_SendGamepadEffect().
// SDL3's HIDAPI PS5 driver wraps this 47-byte struct into USB report 0x02 or BT report 0x31 (+CRC32).
// Layout (matching SDL_hidapi_ps5.c DS5EffectsState_t):
//   [0]      ucEnableBits1  (bit 2 = right trigger, bit 3 = left trigger)
//   [1]      ucEnableBits2  (bit 2 = LED color)
//   [2..9]   rumble / mic / mute (zeroed when not enabled)
//   [10..20] rgucRightTriggerEffect[11]
//   [21..31] rgucLeftTriggerEffect[11]
//   [32..43] reserved / LED brightness / player LEDs
//   [44]     ucLedRed
//   [45]     ucLedGreen
//   [46]     ucLedBlue
inline std::array<uint8_t, 47> build_ds5_effects_packet(const DualSenseTriggerEffect& left,
                                                        const DualSenseTriggerEffect& right,
                                                        bool include_led = false,
                                                        DualSenseRGB led = {}) {
    std::array<uint8_t, 47> pkt{};
    pkt[0] = 0x04u | 0x08u; // Enable right + left adaptive trigger effects
    encode_ds5_trigger_block(right, &pkt[10]);
    encode_ds5_trigger_block(left, &pkt[21]);
    if (include_led) {
        pkt[1] = 0x04u; // Enable lightbar RGB update
        pkt[44] = led.r;
        pkt[45] = led.g;
        pkt[46] = led.b;
    }
    return pkt;
}

struct DualSenseTriggerPair {
    DualSenseTriggerEffect left;
    DualSenseTriggerEffect right;
    bool operator==(const DualSenseTriggerPair& o) const = default;
};

// Computes adaptive trigger profiles for LCS gameplay (on-foot weapons & vehicles).
inline DualSenseTriggerPair compute_dualsense_triggers(const DualSenseTelemetry& t,
                                                       bool enabled,
                                                       DualSenseTriggerStrength strength) {
    if (!enabled || strength == DualSenseTriggerStrength::Off || t.in_menu || !t.in_gameplay) {
        return {DualSenseTriggerEffect::off(), DualSenseTriggerEffect::off()};
    }

    DualSenseTriggerEffect left = DualSenseTriggerEffect::off();
    DualSenseTriggerEffect right = DualSenseTriggerEffect::off();

    if (t.in_vehicle) {
        // Gas pedal (R2): firmer initial resistance from standstill, lighter at cruising speed.
        const float speed_t = std::clamp(t.vehicle_speed_kmh / 140.0f, 0.0f, 1.0f);
        const uint8_t gas_force = static_cast<uint8_t>(std::lround(155.0f - 55.0f * speed_t));
        right = DualSenseTriggerEffect::continuous(24, gas_force);

        // Brake pedal (L2): progressive resistance; hard braking at speed engages ABS pulse.
        if (t.lt > 0.55f && t.vehicle_speed_kmh > 45.0f) {
            left = DualSenseTriggerEffect::vibration(30, 175, 22);
        } else {
            const uint8_t brake_force = static_cast<uint8_t>(std::lround(115.0f + 75.0f * speed_t));
            left = DualSenseTriggerEffect::continuous(28, brake_force);
        }
    } else {
        // On-foot weapon profiles (LCS weapon slots 0..8)
        switch (t.weapon_slot) {
            case 3: // Handgun (9mm / .357)
                left  = DualSenseTriggerEffect::continuous(40, 85);
                right = DualSenseTriggerEffect::section(42, 132, 165);
                break;
            case 4: // Shotgun (heavy crisp wall)
                left  = DualSenseTriggerEffect::continuous(35, 110);
                right = DualSenseTriggerEffect::section(36, 155, 235);
                break;
            case 5: // SMG (fast automatic vibration)
                left  = DualSenseTriggerEffect::continuous(40, 95);
                right = (t.rt > 0.25f)
                    ? DualSenseTriggerEffect::vibration(38, 160, 26)
                    : DualSenseTriggerEffect::section(40, 120, 145);
                break;
            case 6: // Assault Rifle (AK-47 / M4)
                left  = DualSenseTriggerEffect::continuous(35, 115);
                right = (t.rt > 0.25f)
                    ? DualSenseTriggerEffect::vibration(36, 200, 19)
                    : DualSenseTriggerEffect::section(36, 138, 195);
                break;
            case 7: // Heavy (RPG / Minigun / Flamethrower)
                left  = DualSenseTriggerEffect::continuous(30, 135);
                right = (t.rt > 0.25f)
                    ? DualSenseTriggerEffect::vibration(30, 240, 15)
                    : DualSenseTriggerEffect::section(32, 155, 245);
                break;
            case 8: // Sniper Rifle (precision heavy wall)
                left  = DualSenseTriggerEffect::continuous(32, 125);
                right = DualSenseTriggerEffect::section(52, 165, 240);
                break;
            default: // Fists / melee / thrown: keep triggers light & snappy
                left  = DualSenseTriggerEffect::off();
                right = DualSenseTriggerEffect::off();
                break;
        }
    }

    return {
        scale_trigger_effect(left, strength),
        scale_trigger_effect(right, strength),
    };
}

// Computes the live DualSense LED light bar color.
inline DualSenseRGB compute_dualsense_lightbar(const DualSenseTelemetry& t,
                                               DualSenseLightbarMode mode,
                                               float& anim_phase) {
    if (mode == DualSenseLightbarMode::Off) {
        return {0, 0, 0};
    }
    if (mode == DualSenseLightbarMode::Static) {
        return {0, 140, 255};
    }

    // Dynamic mode
    const float dt = std::clamp(t.dt_sec, 0.0f, 0.1f);
    if (t.in_menu || !t.in_gameplay) {
        return {0, 55, 140}; // Calm dim Liberty City blue in menus
    }
    if (t.damage_flash_sec > 0.0f) {
        return {255, 10, 10}; // Immediate damage hit flash
    }
    if (t.wanted_level > 0) {
        // Classic GTA Police Red/Blue siren strobe; faster at higher wanted stars (1★..6★)
        const float hz = 2.5f + 0.75f * static_cast<float>(std::clamp(t.wanted_level, 1, 6));
        anim_phase = std::fmod(anim_phase + dt * hz, 1.0f);
        return (anim_phase < 0.5f) ? DualSenseRGB{255, 12, 12} : DualSenseRGB{12, 60, 255};
    }
    if (t.health > 0.0f && t.health <= 25.0f) {
        // Low health crimson heartbeat pulse
        anim_phase = std::fmod(anim_phase + dt * 2.0f, 1.0f);
        const float pulse = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(anim_phase * 6.2831853f));
        return {static_cast<uint8_t>(std::lround(230.0f * pulse)), 8, 8};
    }
    if (t.in_vehicle) {
        return {255, 130, 20}; // Warm Liberty City amber while driving
    }
    return {0, 160, 255}; // Signature cyan on foot
}

} // namespace lcs::input
