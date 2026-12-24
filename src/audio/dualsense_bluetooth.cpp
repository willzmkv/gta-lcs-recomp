#include "dualsense_bluetooth.h"

#if defined(LCS_HAS_SDL3)

#include <SDL3/SDL.h>
#include <opus.h>

#include <algorithm>
#include <cmath>
#include <thread>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace lcs::audio {

using namespace ds_bt;
using Clock = std::chrono::steady_clock;

namespace {
constexpr std::chrono::nanoseconds kBlockTime{int64_t(1'000'000'000) * kFrame / kRate};
}

BluetoothSound::BluetoothSound(SDL_hid_device* dev) : m_dev(dev), m_encoder(nullptr, opus_encoder_destroy), m_next(Clock::now()) {
    int error = OPUS_OK;
    m_encoder.reset(opus_encoder_create(kRate, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error));
    if (m_encoder) {
        opus_encoder_ctl(m_encoder.get(), OPUS_SET_BITRATE(kOpusBytes * 8 * (kRate / kOpusFrame)));
        opus_encoder_ctl(m_encoder.get(), OPUS_SET_VBR(0));
        opus_encoder_ctl(m_encoder.get(), OPUS_SET_COMPLEXITY(5));
    }
#if defined(LCS_PLATFORM_WINDOWS)
    // Plain sleeps last up to 15.6 ms for a program without a visible window, whatever timeBeginPeriod asked for.
    m_timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* high resolution */, TIMER_ALL_ACCESS);
#endif
}

BluetoothSound::~BluetoothSound() {
#if defined(LCS_PLATFORM_WINDOWS)
    if (m_timer) CloseHandle(m_timer);
#endif
    if (m_dev) SDL_hid_close(m_dev);
}

bool BluetoothSound::send(const uint8_t* data, size_t size) {
    if (SDL_hid_write(m_dev, data, size) >= 0) {
        m_failed = 0;
        return true;
    }
    ++m_errors;
    return ++m_failed < 3;
}

// The controller's own reports: whether it is still there, and whether a headset is in its socket.
bool BluetoothSound::read_state() {
    uint8_t in[600];
    int got;
    while ((got = SDL_hid_read_timeout(m_dev, in, sizeof(in), 0)) > 0) {
        if (got < 56 || in[0] != 0x31 || !(in[1] & 1)) continue;
        const bool headset = (in[2 + 53] & 1) != 0;
        if (headset != m_headset) m_routed = false;
        m_headset = headset;
    }
    return got == 0;
}

void BluetoothSound::wait_turn() {
    m_next += kBlockTime;
    const auto now = Clock::now();
    if (now > m_next + kBlockTime * 4) {  // held up for long: start over, instead of sending a burst
        m_next = now;
        ++m_late;
        return;
    }
    if (m_next <= now) return;
#if defined(LCS_PLATFORM_WINDOWS)
    if (m_timer) {
        LARGE_INTEGER due;
        due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(m_next - now).count() / 100;
        if (SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(m_timer, 100);
            return;
        }
    }
#endif
    std::this_thread::sleep_until(m_next);
}

bool BluetoothSound::send_blocks() {
    const bool speaker = std::any_of(m_speaker.begin(), m_speaker.end(), [](float v) { return std::abs(v) > 4.0f / 32768.0f; });
    const bool coils = std::any_of(m_coils.begin(), m_coils.end(), [](int8_t v) { return v != 0; });
    const Gate::Send what = m_gate.next(speaker, coils);
    if (what != Gate::Send::Sound) m_routed = false;  // said again before the next sound: the controller may forget it
    if (what == Gate::Send::Nothing) return true;
    if (what == Gate::Send::Haptics) {
        ++m_haptics;
        const auto r = m_reports.haptics(m_coils);
        return send(r.data(), r.size());
    }
    if (!m_routed) {
        const auto r = m_reports.route(m_headset);
        if (!send(r.data(), r.size())) return false;
        opus_encoder_ctl(m_encoder.get(), OPUS_RESET_STATE);
        m_routed = true;
    }
    Speaker opus{};
    for (int b = 0; b < kBlocks; ++b) {
        if (opus_encode_float(m_encoder.get(), &m_speaker[static_cast<size_t>(b * kOpusFrame * 2)], kOpusFrame,
                              &opus[static_cast<size_t>(b * kOpusBytes)], kOpusBytes) != kOpusBytes) {
            ++m_errors;
            return true;  // never a broken frame
        }
    }
    ++m_sounds;
    const auto r = m_reports.sound(m_coils, opus, m_headset);
    return send(r.data(), r.size());
}

bool BluetoothSound::play(const float* quad) {
    speaker_block(quad, m_headset, &m_speaker[static_cast<size_t>(m_block * kOpusFrame * 2)]);
    m_decimator.block(quad, &m_coils[static_cast<size_t>(m_block * kHapticBytes)]);
    if (++m_block == kBlocks) {
        m_block = 0;
        if (!read_state() || !send_blocks()) {
            m_failed = 3;
            return false;
        }
    }
    wait_turn();
    return true;
}

void BluetoothSound::finish() {
    static const std::array<float, kFrame * 4> kSilence{};
    for (int i = 0; i < 16 && m_failed < 3; ++i) play(kSilence.data());  // 0.17 s
}

std::string BluetoothSound::summary() const {
    return std::to_string(m_sounds) + " sound and " + std::to_string(m_haptics) + " haptic reports, " +
           std::to_string(m_errors) + " errors, " + std::to_string(m_late) + " late";
}

}  // namespace lcs::audio

#endif
