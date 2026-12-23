#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace lcs::game {

// A matrix as the game keeps it: right, forward, up and position, four floats each. The fourth ones are not part of it.
using Mat = std::array<float, 16>;

// a, then b.
inline Mat after(const Mat& a, const Mat& b) {
    Mat m = a;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 3; ++c) {
            m[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + (r == 3 ? b[12 + c] : 0.0f);
        }
    }
    return m;
}

// The way back from a place without scale.
inline Mat undo(const Mat& a) {
    Mat m = a;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) m[r * 4 + c] = a[c * 4 + r];
    }
    for (int c = 0; c < 3; ++c) m[12 + c] = -(a[12] * a[c * 4] + a[13] * a[c * 4 + 1] + a[14] * a[c * 4 + 2]);
    return m;
}

// One walk cycle of a pedestrian, taken from a real one as it walks by: the bones relative to its own place, some
// thirty times a second, until the first pose comes back. After that it plays for ever, and anybody with that body can
// walk with it, each at their own moment of it.
class WalkCycle {
public:
    static constexpr float kStep = 1.0f / 31.0f;                    // seconds between two poses
    static constexpr float kShortest = 0.7f, kLongest = 2.2f;       // seconds a cycle may take
    static constexpr float kSame = 0.02f;                           // metres a bone is off, on average, in "the same" pose

    static constexpr float kApart = 0.10f;                          // and at its other end
    static constexpr float kSlowest = 0.7f, kFastest = 2.4f;        // metres a second, walking

    bool watching() const { return !m_ready && !m_times.empty(); }
    bool ready() const { return m_ready; }
    size_t bones() const { return m_bones; }
    float seconds() const { return m_length; }
    float speed() const { return m_speed; } // metres a second, of the one it was taken from

    void restart() {
        if (m_ready) return;
        m_poses.clear();
        m_times.clear();
        m_clock = m_way = 0.0f;
        m_best = 0;
        m_best_off = kSame;
        m_furthest = 0.0f;
    }

    // `dt` and `way`: the seconds and the metres since the last call; `bones`: relative to the walker's place.
    void add(float dt, float way, const std::vector<Mat>& bones) {
        if (m_ready || bones.empty()) return;
        if (bones.size() != m_bones) {
            m_bones = bones.size();
            restart();
        }
        if (!m_times.empty()) {
            m_clock += dt;
            m_way += way;
            if (m_clock - m_times.back() < kStep) return;
        }
        const size_t n = m_times.size();
        const float off = n ? difference(bones, 0) : 0.0f;
        m_furthest = std::max(m_furthest, off);
        if (n && m_clock >= kShortest) {
            if (off < m_best_off && m_furthest > kApart) {
                m_best_off = off;
                m_best = n;
            } else if (m_best && off > m_best_off + 0.01f) { // it has gone past
                m_length = m_times[m_best];
                m_speed = m_best_way / m_length;
                if (m_speed < kSlowest || m_speed > kFastest) return restart();
                m_times.resize(m_best);
                m_poses.resize(m_best * m_bones);
                m_poses.shrink_to_fit();
                m_ready = true;
                return;
            }
            if (m_best == n) m_best_way = m_way;
            if (m_clock > kLongest) return restart(); // it turned, stopped or did something else
        }
        m_times.push_back(m_clock);
        m_poses.insert(m_poses.end(), bones.begin(), bones.end());
    }

    // The pose at a moment of the cycle: `bones()` matrices.
    const Mat* pose(float seconds) const {
        const float t = seconds - std::floor(seconds / m_length) * m_length;
        const size_t i = static_cast<size_t>(std::upper_bound(m_times.begin(), m_times.end(), t) - m_times.begin());
        return &m_poses[(i ? i - 1 : 0) * m_bones];
    }

private:
    float difference(const std::vector<Mat>& bones, size_t pose) const {
        float sum = 0.0f;
        for (size_t b = 0; b < m_bones; ++b) {
            const Mat& p = m_poses[pose * m_bones + b];
            sum += std::sqrt((p[12] - bones[b][12]) * (p[12] - bones[b][12]) + (p[13] - bones[b][13]) * (p[13] - bones[b][13]) +
                             (p[14] - bones[b][14]) * (p[14] - bones[b][14]));
        }
        return sum / static_cast<float>(m_bones);
    }

    std::vector<Mat> m_poses;
    std::vector<float> m_times;
    size_t m_bones = 0, m_best = 0;
    float m_clock = 0.0f, m_way = 0.0f, m_best_off = kSame, m_furthest = 0.0f, m_best_way = 0.0f, m_length = 1.0f, m_speed = 0.0f;
    bool m_ready = false;
};

} // namespace lcs::game
