#pragma once

#include <cstddef>
#include <cstdint>

namespace lcs::audio {

// Streams low-pass filtered stereo game audio to a PS5 DualSense: by cable, through its 4-channel sound card
// (channels 3 & 4 = voice-coil haptic actuators; channels 1 & 2 = built-in speaker, silent unless pad.ds_speaker
// sends it the game's sound); by Bluetooth, through its HID reports (dualsense_bluetooth.h).
class DualSenseHaptics {
public:
    static DualSenseHaptics& instance();

    void start();
    void stop();

    // Live settings (thread-safe, lock-free atomics)
    void set_enabled(bool enabled);
    void set_strength(int percent); // 0..100
    void set_master_scale(float scale); // 0..2 (from pad_vibration / 100, or 0 in menus)

    // pad.ds_speaker: 0 silent, 1 all the game's sound, 2 the police dispatcher only (lcs_police_radio).
    void set_speaker_mode(int mode);
    // The mode in effect: 0 while no controller is playing.
    int speaker_mode() const;
    void push_speaker_s16(const int16_t* interleaved_lr, size_t frame_count, uint32_t sample_rate);

    bool is_playing() const;

    // Lock-free audio tap called from OpenALBridge::mix_samples(): the game's effects, without the music and the radio.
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
