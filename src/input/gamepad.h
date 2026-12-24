#pragma once

#include <cstdint>
#include "input/dualsense_effects.h"

struct SDL_hid_device;

namespace lcs::input {

enum class ControllerFamily {
    Unknown,
    Xbox,
    PlayStation,
    Nintendo,
};

struct GamepadCapabilities {
    bool has_led = false;
    bool has_rumble = false;
    bool has_trigger_rumble = false;
    bool is_dualsense = false;
};

class GamepadDriver {
public:
    static GamepadDriver& instance();

    bool initialize();
    void shutdown();

    void poll();

    bool is_connected() const;
    const char* get_device_name() const;
    ControllerFamily get_family() const;
    const GamepadCapabilities& get_caps() const;

    void set_led_color(uint8_t r, uint8_t g, uint8_t b);
    // pad.vibration, 0..2: scales every set_rumble() and set_trigger_rumble() from here on.
    void set_vibration(float scale);
    void set_rumble(float low_freq, float high_freq, uint32_t duration_ms = 1000);
    void set_trigger_rumble(float left, float right, uint32_t duration_ms = 1000);
    void set_dualsense_triggers(const DualSenseTriggerEffect& left, const DualSenseTriggerEffect& right);

    // For the sound of a DualSense connected by Bluetooth: a second handle of it, which the caller closes, or null.
    // Any thread may ask; the thread of the controllers opens it, so ask again a little later.
    SDL_hid_device* take_bluetooth_dualsense();
    // DualSense controllers connected by cable.
    int wired_dualsenses() const;

private:
    GamepadDriver();
    ~GamepadDriver();

    GamepadDriver(const GamepadDriver&) = delete;
    GamepadDriver& operator=(const GamepadDriver&) = delete;

    struct Impl;
    Impl* m_impl = nullptr;
};

} // namespace lcs::input
