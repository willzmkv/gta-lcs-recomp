#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>

// The sound of a DualSense connected by Bluetooth. There it has no sound card: the sound goes inside HID output
// reports, the speaker as Opus and the voice coils as 8-bit samples. Sony does not document it; the layout below was
// worked out by the DS5Dongle, SAxense and ds5bridge projects. Everything here is pure (no device access).
namespace lcs::audio::ds_bt {

inline constexpr int kRate = 48000;           // the speaker's rate, and what both paths are fed with
inline constexpr int kFrame = 512;            // input frames per block: 10.667 ms, the pace the controller plays at
inline constexpr int kOpusFrame = 480;        // the same block as the controller wants it: 10 ms of Opus at 48 kHz
inline constexpr int kOpusBytes = 200;        // constant bit rate of 160 kb/s
inline constexpr int kHapticFrame = 32;       // the same block for the voice coils: 32 stereo samples at 3 kHz
inline constexpr int kHapticBytes = kHapticFrame * 2;
inline constexpr int kBlocks = 2;             // blocks in one report
inline constexpr uint8_t kBufferLength = 80;  // what the controller keeps before it plays: about 85 ms (at 32 and less it runs dry)

inline constexpr size_t kStateSize = 78;      // 0x31
inline constexpr size_t kHapticsSize = 142;   // 0x32
inline constexpr size_t kSoundSize = 547;     // 0x39

using Haptics = std::array<int8_t, kHapticBytes * kBlocks>;
using Speaker = std::array<uint8_t, kOpusBytes * kBlocks>;

// The controller ignores a report whose last four bytes are not this sum of the others.
inline uint32_t report_crc(const uint8_t* data, size_t size) {
    static constexpr auto kTable = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    c = kTable[(c ^ 0xA2u) & 0xFF] ^ (c >> 8);  // the Bluetooth header of an output report, which is not in the buffer
    for (size_t i = 0; i < size; ++i) c = kTable[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

// Builds the reports of one connection. Bit 0 of the flags (the microphone) always stays clear: with it the controller
// sends its microphone in the reports of the buttons, and the sticks seem to move by themselves.
class Reports {
public:
    // Routes the sound: to the built-in speaker, or to a headset in the controller's own socket. Only the fields of the
    // sound are marked as valid, so the triggers and the lights stay as they are.
    std::array<uint8_t, kStateSize> route(bool headset) {
        std::array<uint8_t, kStateSize> r{};
        r[0] = 0x31;
        r[1] = next_sequence();
        r[2] = 0x10;
        uint8_t* s = &r[3];
        s[0] = 0x10 | 0x20 | 0x80;     // headphone volume, speaker volume, route
        s[1] = 0x02 | 0x80;            // mutes, speaker gain
        s[4] = 0x64;                   // headphone volume
        s[5] = 0x64;                   // speaker volume: the most the console uses
        s[7] = headset ? 0x00 : 0x30;  // route
        s[37] = 0x02;                  // speaker gain
        seal(r);
        return r;
    }

    // Only the voice coils: a quarter of the radio time of sound().
    std::array<uint8_t, kHapticsSize> haptics(const Haptics& coils) {
        std::array<uint8_t, kHapticsSize> r{};
        r[0] = 0x32;
        r[1] = next_sequence();
        r[2] = 0x91;
        r[3] = 4;
        r[4] = 0x66;
        r[5] = r[6] = kBufferLength;
        r[7] = m_blocks;
        m_blocks = static_cast<uint8_t>(m_blocks + kBlocks);
        r[8] = 0xD2;
        r[9] = kHapticBytes;
        std::memcpy(&r[10], coils.data(), coils.size());
        seal(r);
        return r;
    }

    // The voice coils and the speaker (or the headset).
    std::array<uint8_t, kSoundSize> sound(const Haptics& coils, const Speaker& opus, bool headset) {
        std::array<uint8_t, kSoundSize> r{};
        r[0] = 0x39;
        r[1] = next_sequence();
        r[2] = 0x91;
        r[3] = 6;
        r[4] = 0x7E;
        r[5] = r[6] = r[7] = r[8] = kBufferLength;
        r[9] = m_blocks;
        m_blocks = static_cast<uint8_t>(m_blocks + kBlocks);
        r[10] = 0xD2;
        r[11] = kHapticBytes;
        std::memcpy(&r[12], coils.data(), coils.size());
        r[140] = headset ? 0xD6 : 0xD3;
        r[141] = kOpusBytes;
        std::memcpy(&r[142], opus.data(), opus.size());
        seal(r);
        return r;
    }

private:
    uint8_t next_sequence() {
        const uint8_t s = static_cast<uint8_t>(m_sequence << 4);
        m_sequence = (m_sequence + 1) & 0x0F;
        return s;
    }
    template <size_t N>
    static void seal(std::array<uint8_t, N>& r) {
        const uint32_t c = report_crc(r.data(), N - 4);
        for (size_t i = 0; i < 4; ++i) r[N - 4 + i] = static_cast<uint8_t>(c >> (8 * i));
    }

    uint8_t m_sequence = 0;
    uint8_t m_blocks = 0;
};

// What to send, report by report. The radio also carries the buttons, so silence is not sent; but the controller plays
// late, and keeps what it has not played for the next sound, so some silence goes after each sound.
class Gate {
public:
    enum class Send { Nothing, Haptics, Sound };

    Send next(bool speaker, bool coils) {
        m_speaker_quiet = speaker ? 0 : std::min(m_speaker_quiet + 1, kNever);
        m_quiet = speaker || coils ? 0 : std::min(m_quiet + 1, kNever);
        if (m_quiet > kTail) return Send::Nothing;
        return m_speaker_quiet > kSpeakerTail ? Send::Haptics : Send::Sound;
    }

private:
    static constexpr int kTail = 20;         // 0.4 s
    static constexpr int kSpeakerTail = 94;  // 2 s, so the pauses of a sound do not change the report back and forth
    static constexpr int kNever = 1000;
    int m_speaker_quiet = kNever;
    int m_quiet = kNever;
};

// One block for the speaker: 512 stereo frames (the first two of every four floats) become 480, both sides the same,
// since the controller has one speaker; a headset keeps its two sides.
inline void speaker_block(const float* quad, bool headset, float* stereo) {
    for (int i = 0; i < kOpusFrame; ++i) {
        const float at = static_cast<float>(i) * kFrame / kOpusFrame;
        const int a = static_cast<int>(at);
        const int b = std::min(a + 1, kFrame - 1);
        const float part = at - static_cast<float>(a);
        float lr[2];
        for (int c = 0; c < 2; ++c) lr[c] = std::lerp(quad[a * 4 + c], quad[b * 4 + c], part);
        if (!headset) lr[0] = lr[1] = (lr[0] + lr[1]) * 0.5f;
        stereo[i * 2] = lr[0];
        stereo[i * 2 + 1] = lr[1];
    }
}

// One block for the voice coils: 48 kHz (the last two of every four floats) to 3 kHz, 8 bits. Each sample is an
// average over two of its own periods, so nothing above the 1.5 kHz it can hold comes back as a buzz.
class HapticsDecimator {
public:
    void reset() { m_history = {}; }

    void block(const float* quad, int8_t* out) {
        static const auto kWindow = [] {
            std::array<float, kTaps> w{};
            float sum = 0.0f;
            for (int i = 0; i < kTaps; ++i)
                sum += w[i] = 0.5f - 0.5f * std::cos(2.0f * std::numbers::pi_v<float> * (static_cast<float>(i) + 0.5f) / kTaps);
            for (float& v : w) v /= sum;
            return w;
        }();
        std::array<float, (kTaps - kStep + kFrame) * 2> all;
        std::copy(m_history.begin(), m_history.end(), all.begin());
        for (int i = 0; i < kFrame; ++i)
            for (int c = 0; c < 2; ++c) all[static_cast<size_t>((kTaps - kStep + i) * 2 + c)] = quad[i * 4 + 2 + c];
        for (int n = 0; n < kHapticFrame; ++n) {
            for (int c = 0; c < 2; ++c) {
                float v = 0.0f;
                for (int k = 0; k < kTaps; ++k) v += all[static_cast<size_t>((n * kStep + k) * 2 + c)] * kWindow[k];
                out[n * 2 + c] = static_cast<int8_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f));
            }
        }
        std::copy(all.end() - static_cast<ptrdiff_t>(m_history.size()), all.end(), m_history.begin());
    }

private:
    static constexpr int kStep = kFrame / kHapticFrame;
    static constexpr int kTaps = kStep * 4;
    std::array<float, (kTaps - kStep) * 2> m_history{};
};

}  // namespace lcs::audio::ds_bt
