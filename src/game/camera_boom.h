#pragma once

#include <algorithm>
#include <cmath>

namespace lcs::game {

// How far behind its target the camera sits when something is in the way: it comes in at once, waits a moment, and goes
// back out by itself. The game put it on the wall and let go only when the full distance was free again, so it seemed
// stuck to the wall while the player turned or walked away.
class CameraBoom {
public:
    static constexpr float kShortest = 0.55f; // metres; closer than this it would be inside the head

    void reset() { m_length = -1.0f; }

    // full: the distance the game wants. centre, sides: how much of it is free straight behind, and at the edges of the
    // picture (full when nothing is there).
    float step(float full, float centre, float sides, float dt) {
        const float want = std::clamp(std::min(centre, sides), std::min(kShortest, full), full);
        if (m_length < 0.0f || dt <= 0.0f || dt > 0.25f) {
            m_length = want;
            m_speed = m_wait = 0.0f;
            return m_length;
        }
        // The camera's own zoom is not an obstacle.
        if (full != m_full && m_full > 0.0f && m_length > m_full - 0.02f) m_length = full;
        m_full = full;
        m_length = std::min(m_length, full);
        if (want < m_length) {
            // Behind a wall it is urgent; with only the picture's edge touching there is time to be gentle.
            const float tau = centre < m_length ? 0.03f : 0.08f;
            m_length = want + (m_length - want) * std::exp(-dt / tau);
            m_speed = 0.0f;
            m_wait = kWait;
        } else if (m_wait > 0.0f) {
            m_wait -= dt;
        } else {
            // A critically damped spring: leaves slowly, arrives slowly, the same at any frame rate.
            constexpr float kRate = 2.0f / 0.35f;
            const float gap = m_length - want, k = std::exp(-kRate * dt), pull = (m_speed + kRate * gap) * dt;
            m_speed = (m_speed - kRate * pull) * k;
            m_length = std::min(want + (gap + pull) * k, want);
        }
        return m_length;
    }

private:
    static constexpr float kWait = 0.12f;
    float m_length = -1.0f;
    float m_full = 0.0f;
    float m_speed = 0.0f;
    float m_wait = 0.0f;
};

} // namespace lcs::game
