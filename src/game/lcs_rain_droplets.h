#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace lcs::game {

inline bool rain_droplets_enabled(const char* env_val) {
    return !(env_val && env_val[0] == '0' && env_val[1] == '\0');
}

struct RainDropletGpu {
    float x = 0.0f;      // normalized screen [0..1]
    float y = 0.0f;      // normalized screen [0..1]
    float radius = 0.0f; // normalized to screen height
    float alpha = 0.0f;  // [0..1]
    float trail = 0.0f;  // 1.0 if sliding drop, 0.0 if bead
    float seed = 0.0f;   // [0..1] organic contour seed
    float tint = 1.0f;
};

struct RainDropletFrameInput {
    float dt = 0.0f;
    float rain = 0.0f;
    bool suppressed = false; // pause / menu / cutscene / interior
    bool sheltered = false;  // under roof / CamNoRain
    float cam_right[3] = {1.0f, 0.0f, 0.0f};
    float cam_fwd[3]   = {0.0f, 1.0f, 0.0f};
    float cam_up[3]    = {0.0f, 0.0f, 1.0f};
    float cam_pos[3]   = {0.0f, 0.0f, 0.0f};
    float splash = 0.0f;
};

// Pure C++20 port of VCS "Xbox Rain Droplets" screen-space droplet simulation.
// Produces up to kMaxDrops normalized screen-space descriptors for pre-HUD GPU refraction.
class RainDropletSim {
public:
    static constexpr size_t kMaxDrops = 640;

    void clear() {
        for (auto& d : m_drops) d.active = false;
        m_out.clear();
        m_spawn_carry = 0.0f;
        m_has_cam = false;
    }

    void step(const RainDropletFrameInput& in) {
        const float dt = std::clamp(in.dt, 0.0f, 0.05f);
        if (in.suppressed) {
            clear();
            return;
        }

        float right_vel = 0.0f, up_vel = 0.0f, fwd_vel = 0.0f;
        if (m_has_cam && dt > 1e-4f) {
            const float dx = in.cam_pos[0] - m_prev_pos[0];
            const float dy = in.cam_pos[1] - m_prev_pos[1];
            const float dz = in.cam_pos[2] - m_prev_pos[2];
            if (dx * dx + dy * dy + dz * dz < 25.0f * 25.0f) {
                const float vx = dx / dt, vy = dy / dt, vz = dz / dt;
                right_vel = vx * in.cam_right[0] + vy * in.cam_right[1] + vz * in.cam_right[2];
                up_vel    = vx * in.cam_up[0]    + vy * in.cam_up[1]    + vz * in.cam_up[2];
                fwd_vel   = vx * in.cam_fwd[0]   + vy * in.cam_fwd[1]   + vz * in.cam_fwd[2];
            }
        }
        m_prev_pos[0] = in.cam_pos[0];
        m_prev_pos[1] = in.cam_pos[1];
        m_prev_pos[2] = in.cam_pos[2];
        m_has_cam = true;

        const float rain = std::clamp(in.rain, 0.0f, 1.0f);
        const float pitch_cos = std::clamp(in.cam_fwd[2], -1.0f, 1.0f);
        const float angle_deg = std::acos(pitch_cos) * (180.0f / static_cast<float>(std::numbers::pi));
        const float upward_amt = std::clamp((140.0f - angle_deg) / 140.0f, 0.0f, 1.0f);

        if (!in.sheltered && rain > 0.01f && upward_amt > 0.01f) {
            const float speed_boost = 1.0f + std::clamp(std::fabs(fwd_vel) * 0.04f, 0.0f, 1.5f);
            const float rate_per_sec = rain * (40.0f + 220.0f * upward_amt) * speed_boost;
            m_spawn_carry += rate_per_sec * dt;
            const int to_spawn = std::min(32, static_cast<int>(m_spawn_carry));
            m_spawn_carry -= static_cast<float>(to_spawn);
            for (int i = 0; i < to_spawn; ++i) {
                const float r_norm = randf(0.0075f, 0.029f);
                const bool sliding = r_norm >= 0.0185f;
                const float ttl = sliding ? randf(2.2f, 3.6f) : randf(1.4f, 2.5f);
                spawn_drop(randf(0.02f, 0.98f), randf(0.02f, 0.98f), r_norm, ttl, sliding, randf(0.75f, 1.0f));
            }
        } else {
            m_spawn_carry = 0.0f;
        }

        if (in.splash > 0.01f) {
            const int count = std::clamp(static_cast<int>(in.splash * 36.0f), 4, 36);
            for (int i = 0; i < count; ++i) {
                const float r_norm = randf(0.010f, 0.034f);
                const bool sliding = r_norm >= 0.020f;
                spawn_drop(randf(0.05f, 0.95f), randf(0.15f, 0.95f), r_norm, randf(1.2f, 2.4f), sliding, 0.95f);
            }
        }

        const float wind_x = -right_vel * 0.012f;
        const float wind_y = up_vel * 0.012f;
        const float radial_blow = std::clamp(fwd_vel * 0.035f, 0.0f, 1.2f);
        for (auto& d : m_drops) {
            if (!d.active) continue;
            d.age += dt;
            if (d.age >= d.ttl) {
                d.active = false;
                continue;
            }
            if (d.moving) {
                const float cx = d.x - 0.5f;
                const float cy = d.y - 0.5f;
                const float grav = (0.045f + 0.055f * std::max(0.0f, 1.0f - std::fabs(pitch_cos))) * (0.7f + 0.6f * d.seed);
                d.vx = std::clamp(wind_x + cx * radial_blow, -0.45f, 0.45f);
                d.vy = std::clamp(grav + wind_y + cy * radial_blow, -0.25f, 0.55f);
                d.x += d.vx * dt;
                d.y += d.vy * dt;
                if (d.x < -0.05f || d.x > 1.05f || d.y < -0.05f || d.y > 1.05f) {
                    d.active = false;
                    continue;
                }
                d.trail_acc += std::hypot(d.vx, d.vy) * dt;
                if (d.trail_acc >= d.size * 0.85f) {
                    d.trail_acc = 0.0f;
                    spawn_drop(d.x, d.y, std::max(0.0055f, d.size * 0.42f), 0.55f, false, 0.65f);
                }
            }
        }

        m_out.clear();
        m_out.reserve(kMaxDrops);
        for (const auto& d : m_drops) {
            if (!d.active) continue;
            const float life = (d.ttl > 0.0f) ? std::clamp(d.age / d.ttl, 0.0f, 1.0f) : 1.0f;
            const float fade_in = std::clamp(d.age / 0.07f, 0.0f, 1.0f);
            const float remain = 1.0f - life;
            const float alpha = fade_in * (remain * remain) * d.alpha_mul * 0.92f;
            if (alpha <= 0.01f) continue;
            m_out.push_back(RainDropletGpu{
                .x = d.x,
                .y = d.y,
                .radius = d.size,
                .alpha = alpha,
                .trail = d.moving ? 1.0f : 0.0f,
                .seed = d.seed,
                .tint = 1.0f,
            });
            if (m_out.size() >= kMaxDrops) break;
        }
    }

    std::span<const RainDropletGpu> droplets() const { return m_out; }

private:
    struct Drop {
        bool active = false;
        bool moving = false;
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float size = 0.0f;
        float age = 0.0f;
        float ttl = 0.0f;
        float alpha_mul = 1.0f;
        float seed = 0.0f;
        float trail_acc = 0.0f;
    };

    float rand01() {
        uint32_t x = m_rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        m_rng = x;
        return static_cast<float>(x & 0x00ffffffu) * (1.0f / 16777216.0f);
    }

    float randf(float lo, float hi) {
        return lo + (hi - lo) * rand01();
    }

    void spawn_drop(float x, float y, float size, float ttl, bool moving, float alpha_mul) {
        for (size_t i = 0; i < kMaxDrops; ++i) {
            const size_t idx = (m_cursor + i) % kMaxDrops;
            if (!m_drops[idx].active) {
                m_drops[idx] = Drop{
                    .active = true,
                    .moving = moving,
                    .x = x,
                    .y = y,
                    .size = size,
                    .age = 0.0f,
                    .ttl = ttl,
                    .alpha_mul = alpha_mul,
                    .seed = rand01(),
                    .trail_acc = 0.0f,
                };
                m_cursor = (idx + 1) % kMaxDrops;
                return;
            }
        }
    }

    std::array<Drop, kMaxDrops> m_drops{};
    std::vector<RainDropletGpu> m_out;
    size_t m_cursor = 0;
    uint32_t m_rng = 0x13579BDFu;
    float m_spawn_carry = 0.0f;
    bool m_has_cam = false;
    float m_prev_pos[3] = {0.0f, 0.0f, 0.0f};
};

} // namespace lcs::game
