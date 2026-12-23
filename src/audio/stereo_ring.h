#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace lcs::audio {

// Stereo sound from one thread to another (one writer, one reader, no locks), from the writer's sample rate to the
// reader's. The reader waits for a little more than one push before it starts, so the two clocks may drift, and jumps
// ahead when too much is waiting, so the delay stays short.
class StereoRing {
public:
    void push(const int16_t* lr, size_t frames, uint32_t rate) {
        if (!lr || frames == 0) return;
        frames = std::min<size_t>(frames, kFrames / 4);
        const uint32_t wp = m_write.load(std::memory_order_relaxed);
        for (size_t i = 0; i < frames; ++i) {
            const uint32_t k = (wp + static_cast<uint32_t>(i)) & kMask;
            m_data[k * 2] = lr[i * 2];
            m_data[k * 2 + 1] = lr[i * 2 + 1];
        }
        m_rate.store(rate, std::memory_order_relaxed);
        m_chunk.store(static_cast<uint32_t>(frames), std::memory_order_relaxed);
        m_write.store(wp + static_cast<uint32_t>(frames), std::memory_order_release);
    }

    // Always fills `lr`; silence when there is nothing to play.
    void pop(int16_t* lr, size_t frames, uint32_t rate) {
        const uint32_t wp = m_write.load(std::memory_order_acquire);
        const uint32_t cushion = m_chunk.load(std::memory_order_relaxed) * 3 / 2 + 64;
        uint32_t waiting = wp - m_read;
        if (waiting > cushion * 3 || waiting > kFrames / 2) {
            m_read = wp - cushion;
            waiting = cushion;
            m_part = 0.0;
        }
        if (!m_running && waiting >= cushion) m_running = true;
        const double step = static_cast<double>(m_rate.load(std::memory_order_relaxed)) / std::max<uint32_t>(rate, 1);
        for (size_t i = 0; i < frames; ++i) {
            if (!m_running || wp - m_read < 2) {
                m_running = false;
                std::fill(lr + i * 2, lr + frames * 2, int16_t(0));
                return;
            }
            const uint32_t a = m_read & kMask, b = (m_read + 1) & kMask;
            for (int c = 0; c < 2; ++c) {
                const double v = m_data[a * 2 + c] + (m_data[b * 2 + c] - m_data[a * 2 + c]) * m_part;
                lr[i * 2 + c] = static_cast<int16_t>(v);
            }
            m_part += step;
            const uint32_t whole = std::min(static_cast<uint32_t>(m_part), wp - m_read);
            m_read += whole;
            m_part -= whole;
        }
    }

    // Reader only: forget what is waiting.
    void clear() {
        m_read = m_write.load(std::memory_order_acquire);
        m_part = 0.0;
        m_running = false;
    }

private:
    static constexpr uint32_t kFrames = 16384;  // power of 2: 341 ms at 48 kHz
    static constexpr uint32_t kMask = kFrames - 1;

    std::array<int16_t, kFrames * 2> m_data{};
    std::atomic<uint32_t> m_write{0};
    std::atomic<uint32_t> m_rate{44100};
    std::atomic<uint32_t> m_chunk{512};
    uint32_t m_read = 0;
    double m_part = 0.0;
    bool m_running = false;
};

} // namespace lcs::audio
