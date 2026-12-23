#include "test_harness.h"
#include "input/dualsense_effects.h"
#include "audio/dualsense_haptics_dsp.h"
#include "audio/stereo_ring.h"

#include <cmath>
#include <ostream>
#include <vector>

using namespace lcs::input;
using namespace lcs::audio;

namespace lcs::input {
inline std::ostream& operator<<(std::ostream& os, DualSenseTriggerMode m) {
    return os << static_cast<int>(m);
}
inline std::ostream& operator<<(std::ostream& os, const DualSenseRGB& c) {
    return os << "(" << int(c.r) << "," << int(c.g) << "," << int(c.b) << ")";
}
} // namespace lcs::input

LCS_TEST(ds5_hid_packet_layout_and_trigger_modes) {
    const auto left = DualSenseTriggerEffect::continuous(28, 180);
    const auto right = DualSenseTriggerEffect::section(36, 155, 235);
    const auto pkt = build_ds5_effects_packet(left, right, true, {255, 12, 34});

    EXPECT_EQ(pkt.size(), size_t(47));
    EXPECT_EQ(pkt[0], uint8_t(0x0Cu)); // right + left triggers enabled
    EXPECT_EQ(pkt[1], uint8_t(0x04u)); // LED enabled
    // Right trigger block [10..20]: Section
    EXPECT_EQ(pkt[10], uint8_t(0x02u));
    EXPECT_EQ(pkt[11], uint8_t(36u));
    EXPECT_EQ(pkt[12], uint8_t(155u));
    EXPECT_EQ(pkt[13], uint8_t(235u));
    // Left trigger block [21..31]: Continuous
    EXPECT_EQ(pkt[21], uint8_t(0x01u));
    EXPECT_EQ(pkt[22], uint8_t(28u));
    EXPECT_EQ(pkt[23], uint8_t(180u));
    // LED RGB [44..46]
    EXPECT_EQ(pkt[44], uint8_t(255u));
    EXPECT_EQ(pkt[45], uint8_t(12u));
    EXPECT_EQ(pkt[46], uint8_t(34u));

    // Vibration packet byte order: [0x06, frequency, amplitude, start_pos]
    const auto vib_pkt = build_ds5_effects_packet(
        DualSenseTriggerEffect::off(), DualSenseTriggerEffect::vibration(44, 135, 18), false);
    EXPECT_EQ(vib_pkt[10], uint8_t(0x06u));
    EXPECT_EQ(vib_pkt[11], uint8_t(18u));  // frequency Hz
    EXPECT_EQ(vib_pkt[12], uint8_t(135u)); // amplitude
    EXPECT_EQ(vib_pkt[13], uint8_t(44u));  // start position

    // Off packet without LED
    const auto off_pkt = build_ds5_effects_packet(DualSenseTriggerEffect::off(), DualSenseTriggerEffect::off(), false);
    EXPECT_EQ(off_pkt[1], uint8_t(0x00u));
    EXPECT_EQ(off_pkt[10], uint8_t(0x05u));
    EXPECT_EQ(off_pkt[21], uint8_t(0x05u));
}

LCS_TEST(adaptive_triggers_weapons_vehicles_and_strength_scaling) {
    DualSenseTelemetry tel{};
    tel.in_menu = false;
    tel.in_gameplay = true;

    // Handgun ammo-driven shot tracker: measures real 4 Hz fire cadence from ammo decrements
    // and automatically returns to Section wall on reload/stop, or Off when empty.
    DualSenseShotTracker tracker{};
    tracker.update(3, 50, 0.016f);
    // Simulate 2 shots spaced 250 ms apart (4 Hz)
    EXPECT_TRUE(tracker.update(3, 49, 0.016f));
    for (int i = 0; i < 14; ++i) tracker.update(3, 49, 0.016f);
    EXPECT_TRUE(tracker.update(3, 48, 0.016f));

    tel.in_vehicle = false;
    tel.weapon_slot = 3;
    tel.ammo_total = 48;
    tel.shot_kick_sec = tracker.kick_sec;
    tel.measured_fire_hz = tracker.cadence_hz(0);
    const auto hg_fire = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Strong);
    EXPECT_EQ(hg_fire.right.mode, DualSenseTriggerMode::Vibration);
    EXPECT_TRUE(hg_fire.right.frequency >= 3 && hg_fire.right.frequency <= 5);

    // After ammo stops dropping (reload / stopped firing), returns to crisp Section wall
    for (int i = 0; i < 15; ++i) tracker.update(3, 48, 0.016f);
    tel.shot_kick_sec = tracker.kick_sec;
    const auto hg_idle = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Strong);
    EXPECT_EQ(hg_idle.right.mode, DualSenseTriggerMode::Section);

    // Empty weapon (ammo == 0): R2 goes Off (dry trigger)
    tel.ammo_total = 0;
    const auto hg_empty = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Strong);
    EXPECT_EQ(hg_empty.right.mode, DualSenseTriggerMode::Off);

    // Shotgun: heavy section break on R2, continuous aim tension on L2
    tel.weapon_slot = 4;
    tel.ammo_total = 20;
    tel.shot_kick_sec = 0.0f;
    const auto sg_strong = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Strong);
    const auto sg_weak = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Weak);
    EXPECT_EQ(sg_strong.right.mode, DualSenseTriggerMode::Section);
    EXPECT_EQ(sg_strong.left.mode, DualSenseTriggerMode::Continuous);
    EXPECT_TRUE(sg_weak.right.force < sg_strong.right.force);
    EXPECT_TRUE(sg_weak.right.force > 0);

    // SMG firing at ~16 Hz (62 ms between bullets): cadence matches real ammo decrement rate
    DualSenseShotTracker smg_tracker{};
    smg_tracker.update(5, 120, 0.016f);
    smg_tracker.update(5, 119, 0.062f);
    smg_tracker.update(5, 118, 0.062f);
    tel.weapon_slot = 5;
    tel.ammo_total = 118;
    tel.shot_kick_sec = smg_tracker.kick_sec;
    tel.measured_fire_hz = smg_tracker.cadence_hz(0);
    const auto smg_fire = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Strong);
    EXPECT_EQ(smg_fire.right.mode, DualSenseTriggerMode::Vibration);
    EXPECT_TRUE(smg_fire.right.frequency >= 14 && smg_fire.right.frequency <= 18);

    // Vehicle braking at any speed: smooth, firm continuous resistance (NEVER gun-like vibration!)
    tel.in_vehicle = true;
    tel.vehicle_speed_kmh = 90.0f;
    tel.lt = 0.9f;
    tel.rt = 0.0f;
    const auto veh_brake = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Strong);
    EXPECT_EQ(veh_brake.left.mode, DualSenseTriggerMode::Continuous);
    EXPECT_EQ(veh_brake.right.mode, DualSenseTriggerMode::Continuous);
    EXPECT_TRUE(veh_brake.left.force > veh_brake.right.force);
    // Stable across speed changes (no per-frame HID spam / mechanical clicking)
    tel.vehicle_speed_kmh = 115.0f;
    const auto veh_fast = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Strong);
    EXPECT_EQ(veh_fast.left.force, veh_brake.left.force);
    EXPECT_EQ(veh_fast.right.force, veh_brake.right.force);

    // Disabled or in menu: triggers strictly Off
    const auto dis = compute_dualsense_triggers(tel, false, DualSenseTriggerStrength::Strong);
    EXPECT_EQ(dis.left.mode, DualSenseTriggerMode::Off);
    EXPECT_EQ(dis.right.mode, DualSenseTriggerMode::Off);
    tel.in_menu = true;
    const auto menu = compute_dualsense_triggers(tel, true, DualSenseTriggerStrength::Strong);
    EXPECT_EQ(menu.left.mode, DualSenseTriggerMode::Off);
    EXPECT_EQ(menu.right.mode, DualSenseTriggerMode::Off);
}

LCS_TEST(dynamic_lightbar_wanted_damage_vehicle_and_modes) {
    DualSenseTelemetry tel{};
    tel.in_menu = false;
    tel.in_gameplay = true;
    tel.dt_sec = 0.05f;
    float phase = 0.0f;

    // Off & Static
    EXPECT_EQ(compute_dualsense_lightbar(tel, DualSenseLightbarMode::Off, phase), (DualSenseRGB{0, 0, 0}));
    EXPECT_EQ(compute_dualsense_lightbar(tel, DualSenseLightbarMode::Static, phase), (DualSenseRGB{0, 140, 255}));

    // On foot cyan vs vehicle amber
    tel.in_vehicle = false;
    EXPECT_EQ(compute_dualsense_lightbar(tel, DualSenseLightbarMode::Dynamic, phase), (DualSenseRGB{0, 160, 255}));
    tel.in_vehicle = true;
    EXPECT_EQ(compute_dualsense_lightbar(tel, DualSenseLightbarMode::Dynamic, phase), (DualSenseRGB{255, 130, 20}));

    // Wanted level: alternates red and blue
    tel.wanted_level = 3;
    phase = 0.0f;
    const auto c1 = compute_dualsense_lightbar(tel, DualSenseLightbarMode::Dynamic, phase);
    EXPECT_TRUE(c1.r > 200 && c1.b < 50);
    phase = 0.55f;
    const auto c2 = compute_dualsense_lightbar(tel, DualSenseLightbarMode::Dynamic, phase);
    EXPECT_TRUE(c2.b > 200 && c2.r < 50);

    // Damage flash overrides wanted strobe
    tel.damage_flash_sec = 0.1f;
    const auto dmg = compute_dualsense_lightbar(tel, DualSenseLightbarMode::Dynamic, phase);
    EXPECT_EQ(dmg, (DualSenseRGB{255, 10, 10}));
}

LCS_TEST(usb_padhaptics_dsp_silent_speaker_and_lowpass_response) {
    DualSenseHapticsDsp dsp;
    dsp.reset(48000, 180.0f);

    // Gain table monotonicity (0 dB = 1.0, +8 dB ~= 2.51, +14 dB ~= 5.01)
    EXPECT_TRUE(std::abs(DualSenseHapticsDsp::gain_db_to_linear(0) - 1.0f) < 0.01f);
    EXPECT_TRUE(std::abs(DualSenseHapticsDsp::gain_db_to_linear(8) - 2.5119f) < 0.02f);
    EXPECT_TRUE(std::abs(DualSenseHapticsDsp::gain_db_to_linear(14) - 5.0119f) < 0.02f);

    // Compare 60 Hz bass vs 8000 Hz treble
    constexpr size_t N = 2400;
    std::vector<int16_t> bass(N * 2), treble(N * 2);
    std::vector<float> out_bass(N * 4), out_treble(N * 4);
    for (size_t i = 0; i < N; ++i) {
        const float t = static_cast<float>(i) / 48000.0f;
        const int16_t b = static_cast<int16_t>(std::sin(6.2831853f * 60.0f * t) * 16000.0f);
        const int16_t tr = static_cast<int16_t>(std::sin(6.2831853f * 8000.0f * t) * 16000.0f);
        bass[i * 2] = bass[i * 2 + 1] = b;
        treble[i * 2] = treble[i * 2 + 1] = tr;
    }

    dsp.process_stereo_s16_to_4ch_f32(bass.data(), out_bass.data(), N, 8, 1.0f);
    dsp.reset(48000, 180.0f);
    dsp.process_stereo_s16_to_4ch_f32(treble.data(), out_treble.data(), N, 8, 1.0f);

    float peak_bass = 0.0f, peak_treble = 0.0f;
    for (size_t i = 400; i < N; ++i) {
        // Built-in speaker channels 0 & 1 MUST be strictly silent
        EXPECT_EQ(out_bass[i * 4 + 0], 0.0f);
        EXPECT_EQ(out_bass[i * 4 + 1], 0.0f);
        EXPECT_EQ(out_treble[i * 4 + 0], 0.0f);
        EXPECT_EQ(out_treble[i * 4 + 1], 0.0f);
        // Actuator channels 2 & 3 bounded in [-1, 1]
        EXPECT_TRUE(std::abs(out_bass[i * 4 + 2]) <= 1.0f);
        EXPECT_TRUE(std::abs(out_bass[i * 4 + 3]) <= 1.0f);
        peak_bass = std::max(peak_bass, std::abs(out_bass[i * 4 + 2]));
        peak_treble = std::max(peak_treble, std::abs(out_treble[i * 4 + 2]));
    }
    EXPECT_TRUE(peak_bass > 0.5f);
    EXPECT_TRUE(peak_treble < 0.02f);
}

LCS_TEST(speaker_gets_its_own_sound) {
    DualSenseHapticsDsp dsp;
    dsp.reset(48000, 180.0f);
    const int16_t game[4] = {1000, 1000, 1000, 1000}, radio[4] = {16384, -16384, 0, 8192};
    float quad[8];
    dsp.process_stereo_s16_to_4ch_f32(game, quad, 2, 8, 0.0f, radio);
    EXPECT_EQ(quad[0], 0.5f);
    EXPECT_EQ(quad[1], -0.5f);
    EXPECT_EQ(quad[5], 0.25f);
    EXPECT_EQ(quad[2], 0.0f);  // haptics off: the speaker still plays
}

LCS_TEST(ring_converts_the_sample_rate_without_gaps) {
    // 10 s of a 440 Hz tone, pushed in the mixer's blocks at 44100 Hz and read at 48000 Hz.
    static StereoRing ring;
    std::vector<int16_t> in(1024 * 2), out(480 * 2);
    size_t pushed = 0, read = 0, silent = 0, crossings = 0;
    int16_t last = 0;
    while (read < 480000) {
        while (pushed * 480 < (read + 480) * 441) {
            for (size_t i = 0; i < 1024; ++i) {
                const double t = static_cast<double>(pushed + i) / 44100.0;
                in[i * 2] = in[i * 2 + 1] = static_cast<int16_t>(std::sin(6.283185307 * 440.0 * t) * 12000.0 + 13000.0);
            }
            ring.push(in.data(), 1024, 44100);
            pushed += 1024;
        }
        ring.pop(out.data(), 480, 48000);
        for (size_t i = 0; i < 480; ++i) {
            if (out[i * 2] == 0) ++silent;
            if (last && last < 13000 && out[i * 2] >= 13000) ++crossings;
            last = out[i * 2];
        }
        read += 480;
    }
    EXPECT_TRUE(silent < 4800);  // only while it fills up at the start
    EXPECT_TRUE(crossings > 4340 && crossings < 4410);
}

int main() {
    return ::lcs::test::run_all();
}
