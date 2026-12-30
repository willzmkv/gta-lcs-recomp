#pragma once

#include <algorithm>

namespace lcs::game {

// world.fps_target: how much of the player's distances and population the machine can afford, 0..1.
// The mean frame time of half a second decides. Too slow: it goes down at once. Fast enough: it goes up a little after
// a wait, and the wait grows each time going up made the frames too slow again, so the picture does not swing.
class FrameBudget {
public:
    // limit_fps: the most frames the frame limit and the screen allow (0 = no limit). A target above it could never
    // be reached and would take everything away.
    float step(double period_ms, int target_fps, int limit_fps) {
        if (target_fps <= 0) {
            *this = FrameBudget{};
            return m_value;
        }
        if (limit_fps > 0) target_fps = std::min(target_fps, limit_fps);
        if (period_ms <= 0.0 || period_ms > 250.0) return m_value; // a load or a pause
        m_window_ms += period_ms;
        if (++m_frames < 8 || m_window_ms < 500.0) return m_value;
        const double mean = m_window_ms / m_frames;
        const double goal = 1000.0 / target_fps;
        skip();
        if (mean > goal * 1.04) {
            m_value = std::max(0.0f, m_value - (mean > goal * 1.25 ? 0.15f : 0.05f));
            if (m_raised) m_wait = std::min(m_wait * 2, 64);
            m_raised = false;
            m_good = 0;
        } else if (mean <= goal * 1.015 && m_value < 1.0f && ++m_good >= m_wait) {
            if (m_raised) m_wait = std::max(m_wait / 2, 4); // the last step up held
            m_value = std::min(1.0f, m_value + 0.05f);
            m_raised = true;
            m_good = 0;
        }
        return m_value;
    }

    // Outside the game (menus, cutscenes, pauses): the value stays and the half second starts again.
    void skip() {
        m_window_ms = 0.0;
        m_frames = 0;
    }

    float value() const { return m_value; }

private:
    float  m_value = 1.0f;
    double m_window_ms = 0.0;
    int    m_frames = 0;
    int    m_good = 0; // half seconds with time to spare since the last change
    int    m_wait = 4; // how many of them before going up
    bool   m_raised = false;
};

// The same budget for what is seen to come and go, the distance of the props: it follows down, but goes up again only after
// the budget has been above it for half a minute without a break. Following both ways, half a street blinked.
class SteadyBudget {
public:
    float step(float budget, double period_ms) {
        if (budget <= m_value) {
            m_above_ms = 0.0;
            if (budget < m_value - 0.099f || budget <= 0.0f) m_value = budget; // not for every small step
        } else if (period_ms > 0.0 && period_ms <= 250.0 && (m_above_ms += period_ms) >= 30000.0) {
            m_value = std::min(budget, m_value + 0.25f);
            m_above_ms = 0.0;
        }
        return m_value;
    }
    void reset() { *this = SteadyBudget{}; }
    float value() const { return m_value; }

private:
    float  m_value = 1.0f;
    double m_above_ms = 0.0;
};

// The player's percentage under the budget: from its own value down to `floor`, never above what the player chose.
inline int budgeted(int value, int floor, float budget) {
    if (value <= floor) return value;
    return floor + static_cast<int>((value - floor) * std::clamp(budget, 0.0f, 1.0f) + 0.5f);
}

} // namespace lcs::game
