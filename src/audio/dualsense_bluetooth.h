#pragma once

#if defined(LCS_HAS_SDL3)

#include "dualsense_bt.h"

#include <array>
#include <chrono>
#include <memory>
#include <string>

struct SDL_hid_device;
struct OpusEncoder;

namespace lcs::audio {

// Plays on a DualSense connected by Bluetooth (dualsense_bt.h). SDL keeps its own handle of the controller, for the
// buttons, the triggers and the lights; the controller obeys both.
class BluetoothSound {
public:
    // Takes the handle, which it closes at the end.
    explicit BluetoothSound(SDL_hid_device* dev);
    ~BluetoothSound();
    BluetoothSound(const BluetoothSound&) = delete;
    BluetoothSound& operator=(const BluetoothSound&) = delete;

    bool ok() const { return m_dev && m_encoder; }

    // One block of kFrame frames, [speaker_l, speaker_r, haptic_l, haptic_r] at 48 kHz. Returns when it is time for the
    // next one; false once the controller is gone.
    bool play(const float* quad);

    // Silence until the controller has played what it holds: it would keep the rest for the next program.
    void finish();

    std::string summary() const;

private:
    bool send(const uint8_t* data, size_t size);
    bool send_blocks();
    bool read_state();
    void wait_turn();

    SDL_hid_device* m_dev;
    std::unique_ptr<OpusEncoder, void (*)(OpusEncoder*)> m_encoder;
    void* m_timer = nullptr;
    ds_bt::Reports m_reports;
    ds_bt::Gate m_gate;
    ds_bt::HapticsDecimator m_decimator;
    ds_bt::Haptics m_coils{};
    std::array<float, ds_bt::kOpusFrame * 2 * ds_bt::kBlocks> m_speaker{};
    int m_block = 0;
    bool m_routed = false;   // the controller knows where the sound goes
    bool m_headset = false;  // plugged into the controller
    int m_failed = 0;        // writes in a row
    unsigned m_sounds = 0, m_haptics = 0, m_errors = 0, m_late = 0;
    std::chrono::steady_clock::time_point m_next;
};

}  // namespace lcs::audio

#endif
