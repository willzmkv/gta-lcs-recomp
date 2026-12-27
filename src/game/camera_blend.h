#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lcs::game {

// Raising a gun: the game cut from the camera behind Toni to the one over his shoulder in one frame. The new camera now
// starts where the last picture was taken from and slides into its place. What the mouse turns meanwhile is not delayed:
// only the difference between the two cameras fades.
class CameraBlend {
public:
    struct View { float pos[3]; float yaw; float pitch; }; // pos: from Toni, metres
    static constexpr float kSeconds = 0.24f;

    void start(const View& from, const View& to) {
        m_from = from;
        m_yaw = wrap(from.yaw - to.yaw);
        m_pitch = from.pitch - to.pitch;
        turn(m_from.pos, -from.yaw);
        m_time = 0.0f;
        m_on = true;
    }
    void stop() { m_on = false; }
    bool active() const { return m_on; }

    View step(const View& to, float dt) {
        if (!m_on) return to;
        m_time += std::max(dt, 0.0f);
        const float t = m_time / kSeconds;
        if (t >= 1.0f) {
            m_on = false;
            return to;
        }
        const float k = t * t * (3.0f - 2.0f * t);
        View v = to;
        v.yaw = wrap(to.yaw + m_yaw * (1.0f - k));
        v.pitch = to.pitch + m_pitch * (1.0f - k);
        turn(v.pos, -to.yaw);
        for (int i = 0; i < 3; ++i) v.pos[i] = m_from.pos[i] + (v.pos[i] - m_from.pos[i]) * k;
        turn(v.pos, v.yaw);
        return v;
    }

private:
    static float wrap(float a) { return std::remainder(a, 6.28318530718f); }
    static void turn(float p[3], float yaw) {
        const float c = std::cos(yaw), s = std::sin(yaw), x = p[0], y = p[1];
        p[0] = c * x - s * y;
        p[1] = s * x + c * y;
    }

    View m_from{};
    float m_yaw = 0.0f, m_pitch = 0.0f, m_time = 0.0f;
    bool m_on = false;
};

} // namespace lcs::game
