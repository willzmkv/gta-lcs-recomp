#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace lcs::audio {

// Pure DSP for DualSense 4-channel PadHaptics (matches GTA VI / Clancy behavior):
//   - Channels 0 & 1 (built-in speaker): silent, unless process() is given sound for it (pad.ds_speaker)
//   - Channels 2 & 3 (Left & Right voice-coil actuators): 2nd-order low-pass (~180 Hz)
//     scaled by the strength (pad.ds_haptics_strength, 0..100 %) and soft-limited via tanh.
//     What lasts (engines, sirens, rain) keeps a fifth of it: an idling car next to the player used to shake the
//     controller as hard as a crash. A blow, a shot or an explosion starts at full strength.
class DualSenseHapticsDsp {
public:
    // 100 % plays an impact at twice the level it has in the game's sound; 50 %, 9 dB below that.
    static float strength_to_gain(int percent) {
        return 2.0f * std::pow(static_cast<float>(std::clamp(percent, 0, 100)) / 100.0f, 1.5f);
    }
    static constexpr float kSteadyShare = 0.2f;

    void reset(uint32_t sample_rate = 48000, float cutoff_hz = 180.0f) {
        m_sample_rate = std::max<uint32_t>(8000, sample_rate);
        const double sr = static_cast<double>(m_sample_rate);
        const double fc = std::clamp(static_cast<double>(cutoff_hz), 40.0, sr * 0.25);
        // 2nd-order Butterworth low-pass (Q = 1/sqrt(2))
        const double w0 = 6.28318530717958647692 * fc / sr;
        const double cos_w0 = std::cos(w0);
        const double sin_w0 = std::sin(w0);
        const double alpha = sin_w0 / 1.41421356237309504880;
        const double a0 = 1.0 + alpha;
        m_b0 = static_cast<float>(((1.0 - cos_w0) * 0.5) / a0);
        m_b1 = static_cast<float>((1.0 - cos_w0) / a0);
        m_b2 = m_b0;
        m_a1 = static_cast<float>((-2.0 * cos_w0) / a0);
        m_a2 = static_cast<float>((1.0 - alpha) / a0);
        m_z1_l = m_z2_l = 0.0f;
        m_z1_r = m_z2_r = 0.0f;
        const auto pole = [sr](double seconds) { return static_cast<float>(1.0 - std::exp(-1.0 / (seconds * sr))); };
        m_attack = pole(0.004);
        m_release = pole(0.120);
        m_settle = pole(0.350);
        m_now = m_usual = 0.0f;
    }

    // Processes stereo int16 PCM into 4-channel float32 output (4 floats per frame):
    // [speaker_l, speaker_r, haptic_l, haptic_r]. `speaker`: stereo int16 PCM for the built-in speaker, or null.
    void process_stereo_s16_to_4ch_f32(const int16_t* stereo_in,
                                       float* quad_out,
                                       size_t frame_count,
                                       int strength_percent,
                                       float master_scale = 1.0f,
                                       const int16_t* speaker = nullptr) {
        const float gain = strength_to_gain(strength_percent) * std::clamp(master_scale, 0.0f, 2.0f);
        constexpr float kInvS16 = 1.0f / 32768.0f;
        for (size_t i = 0; i < frame_count; ++i) {
            const float xl = static_cast<float>(stereo_in[i * 2 + 0]) * kInvS16;
            const float xr = static_cast<float>(stereo_in[i * 2 + 1]) * kInvS16;

            // Direct Form II Transposed biquad LPF
            const float yl = m_b0 * xl + m_z1_l;
            m_z1_l = m_b1 * xl - m_a1 * yl + m_z2_l;
            m_z2_l = m_b2 * xl - m_a2 * yl;

            const float yr = m_b0 * xr + m_z1_r;
            m_z1_r = m_b1 * xr - m_a1 * yr + m_z2_r;
            m_z2_r = m_b2 * xr - m_a2 * yr;

            quad_out[i * 4 + 0] = speaker ? static_cast<float>(speaker[i * 2 + 0]) * kInvS16 : 0.0f;
            quad_out[i * 4 + 1] = speaker ? static_cast<float>(speaker[i * 2 + 1]) * kInvS16 : 0.0f;
            // Level now against the level of the last moments: 1 = it has just begun, 0 = it goes on as before.
            const float level = std::max(std::fabs(yl), std::fabs(yr));
            m_now += (level - m_now) * (level > m_now ? m_attack : m_release);
            m_usual += (m_now - m_usual) * m_settle;
            const float fresh = std::clamp((m_now - 1.5f * m_usual) / (m_now + 1e-5f) * 2.0f, 0.0f, 1.0f);
            const float g = gain * (kSteadyShare + (1.0f - kSteadyShare) * fresh);
            quad_out[i * 4 + 2] = std::tanh(yl * g);
            quad_out[i * 4 + 3] = std::tanh(yr * g);
        }
    }

private:
    uint32_t m_sample_rate = 48000;
    float m_b0 = 1.0f, m_b1 = 0.0f, m_b2 = 0.0f, m_a1 = 0.0f, m_a2 = 0.0f;
    float m_z1_l = 0.0f, m_z2_l = 0.0f;
    float m_z1_r = 0.0f, m_z2_r = 0.0f;
    float m_attack = 1.0f, m_release = 1.0f, m_settle = 1.0f;
    float m_now = 0.0f, m_usual = 0.0f;
};

} // namespace lcs::audio
