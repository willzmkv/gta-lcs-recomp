#pragma once

#include <cstddef>
#include <cstdint>

namespace lcs::audio {

// Streams low-pass filtered stereo game audio to a USB-connected PS5 DualSense's
// 4-channel WASAPI audio endpoint (channels 3 & 4 = voice-coil haptic actuators;
// channels 1 & 2 = built-in speaker kept strictly silent).
class DualSenseHaptics {
public:
    static DualSenseHaptics& instance();

    void start();
    void stop();

    // Live settings (thread-safe, lock-free atomics)
    void set_enabled(bool enabled);
    void set_gain_db(int gain_db);
    void set_master_scale(float scale); // 0..2 (from pad_vibration / 100, or 0 in menus)

    bool is_playing() const;

    // Lock-free audio tap called from OpenALBridge::mix_samples().
    void push_stereo_s16(const int16_t* interleaved_lr, size_t frame_count, uint32_t sample_rate);

private:
    DualSenseHaptics();
    ~DualSenseHaptics();
    DualSenseHaptics(const DualSenseHaptics&) = delete;
    DualSenseHaptics& operator=(const DualSenseHaptics&) = delete;

    struct Impl;
    Impl* m_impl = nullptr;
};

} // namespace lcs::audio
