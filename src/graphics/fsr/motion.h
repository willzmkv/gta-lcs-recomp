#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

// What FSR 3.1 / 4.1 need besides the picture, worked out on the CPU for either renderer: the size to draw at, the frame's
// sub-pixel offset, and how each pixel moved since the last frame. The camera's part comes from the matrices of the game's
// own draws; a car, a ped or a prop that moves by itself is the same mesh drawn with another matrix a frame ago.
namespace lcs::graphics::fsr {

// display.upscale_quality: AMD's five modes, by its names: Native AA, Quality, Balanced, Performance, Ultra Performance.
inline float quality_ratio(int quality) {
    constexpr float kRatio[5] = {1.0f, 1.5f, 1.7f, 2.0f, 3.0f};
    return kRatio[std::clamp(quality, 0, 4)];
}
inline uint32_t render_size(uint32_t output, int quality) {
    return std::max(1u, static_cast<uint32_t>(static_cast<float>(output) / quality_ratio(quality)));
}
inline float mip_bias(int quality) { return -std::log2(quality_ratio(quality)) - 1.0f; }

struct Jitter { float x = 0.0f, y = 0.0f; }; // render pixels, right / down
inline float halton(uint32_t index, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    for (; index > 0; index /= base) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(index % base);
    }
    return r;
}
inline Jitter jitter_of(uint64_t frame, int quality) {
    const float ratio = quality_ratio(quality);
    const auto phases = std::max<uint64_t>(8, static_cast<uint64_t>(std::ceil(8.0f * ratio * ratio)));
    const auto i = static_cast<uint32_t>(1 + frame % phases);
    return {halton(i, 2) - 0.5f, halton(i, 3) - 0.5f};
}

// Columns, as OpenGL keeps them. Double: the world's coordinates are in the thousands and a pixel is a small part of one.
struct Mat4 {
    double m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

    static Mat4 from(const float* f) {
        Mat4 r;
        for (int i = 0; i < 16; ++i) r.m[i] = f[i];
        return r;
    }
    void store(float* out) const {
        for (int i = 0; i < 16; ++i) out[i] = static_cast<float>(m[i]);
    }
    Mat4 operator*(const Mat4& b) const {
        Mat4 r;
        for (int c = 0; c < 4; ++c)
            for (int k = 0; k < 4; ++k) {
                double v = 0.0;
                for (int i = 0; i < 4; ++i) v += m[i * 4 + k] * b.m[c * 4 + i];
                r.m[c * 4 + k] = v;
            }
        return r;
    }
};

inline bool invert(const Mat4& in, Mat4& out) {
    double a[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            a[r][c] = in.m[c * 4 + r];
            a[r][c + 4] = r == c ? 1.0 : 0.0;
        }
    for (int i = 0; i < 4; ++i) {
        int p = i;
        for (int r = i + 1; r < 4; ++r)
            if (std::fabs(a[r][i]) > std::fabs(a[p][i])) p = r;
        if (!(std::fabs(a[p][i]) > 1e-14)) return false;
        for (int c = 0; c < 8; ++c) std::swap(a[p][c], a[i][c]);
        const double inv = 1.0 / a[i][i];
        for (double& v : a[i]) v *= inv;
        for (int r = 0; r < 4; ++r) {
            const double k = a[r][i];
            if (r == i || k == 0.0) continue;
            for (int c = 0; c < 8; ++c) a[r][c] -= k * a[i][c];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) out.m[c * 4 + r] = a[r][c + 4];
    return true;
}

// The game's clip space has depth -w..w; the renderers' shaders end with this (shader_compiler.cpp).
inline Mat4 half_depth(const Mat4& p) {
    Mat4 r = p;
    for (int c = 0; c < 4; ++c) r.m[c * 4 + 2] = 0.5 * (p.m[c * 4 + 2] + p.m[c * 4 + 3]);
    return r;
}

// What the depth's 0 and 1 stand for, and the height of the view.
struct Lens { float near_m = 0.5f, far_m = 1000.0f, fov_y = 1.0f; };

struct Camera {
    // The same camera after the origin of the coordinates moved.
    Camera moved(const double step[3]) const {
        Camera c = *this;
        Mat4 back;
        for (int i = 0; i < 3; ++i) back.m[12 + i] = -step[i];
        c.view_projection = view_projection * back;
        for (int i = 0; i < 3; ++i) c.eye[i] += step[i];
        return c;
    }

    bool valid = false;
    Mat4 view_projection;             // without the offset, depth 0..w
    double eye[3] = {}, ahead[3] = {};

    static Camera from(const Mat4& view_projection) {
        Camera c;
        Mat4 inv;
        c.view_projection = half_depth(view_projection);
        if (!invert(c.view_projection, inv)) return c;
        // The eye is where w vanishes for every pixel: the direction of the depth axis taken back to the world.
        const double w = inv.m[11];
        if (std::fabs(w) < 1e-14) return c;
        for (int i = 0; i < 3; ++i) c.eye[i] = inv.m[8 + i] / w;
        const double* m = c.view_projection.m;
        const double len = std::sqrt(m[3] * m[3] + m[7] * m[7] + m[11] * m[11]);
        if (!(len > 0.0)) return c;
        for (int i = 0; i < 3; ++i) c.ahead[i] = m[i * 4 + 3] / len;
        c.valid = true;
        return c;
    }
};

inline bool lens_of(const Camera& c, Lens& out) {
    const double* m = c.view_projection.m;
    const double ww = m[3] * m[3] + m[7] * m[7] + m[11] * m[11];
    if (!c.valid || !(ww > 0.0)) return false;
    const double a = (m[2] * m[3] + m[6] * m[7] + m[10] * m[11]) / ww, b = m[14] - a * m[15]; // depth = a + b / w
    double fy = 0.0;
    for (int i = 0; i < 3; ++i) fy += m[i * 4 + 1] * m[i * 4 + 1] / ww;
    const double n = -b / a, f = b / (1.0 - a);
    if (!(n > 0.0) || !(f > n) || !(fy > 0.0)) return false;
    out = {static_cast<float>(n), static_cast<float>(f), static_cast<float>(2.0 * std::atan(1.0 / std::sqrt(fy)))};
    return true;
}

// A cut or a teleport: nothing of the last frame is of use.
inline bool is_cut(const Camera& now, const Camera& then) {
    if (!now.valid || !then.valid) return true;
    double far2 = 0.0, dot = 0.0;
    for (int i = 0; i < 3; ++i) {
        far2 += (now.eye[i] - then.eye[i]) * (now.eye[i] - then.eye[i]);
        dot += now.ahead[i] * then.ahead[i];
    }
    return far2 > 8.0 * 8.0 || dot < 0.5;
}

// Finds the meshes drawn in this frame in the last one. Several things share a mesh (a car's four wheels, two peds of a
// kind), so all of a mesh are paired together, at the end of the frame, for the least movement in all: the nearest alone
// would take the front wheel of a fast car for its back one.
class MoverHistory {
public:
    static constexpr double kReach = 4.0; // metres from where it was heading: further is something else

    // `pos`: where it is (its first matrix' translation). The index to ask before() with.
    uint32_t add(uint64_t mesh, const double pos[3], const float* matrices, uint32_t floats) {
        Entry e;
        std::copy_n(pos, 3, e.pos);
        e.mesh = mesh;
        e.offset = static_cast<uint32_t>(m_now.data.size());
        e.floats = floats;
        m_now.data.insert(m_now.data.end(), matrices, matrices + floats);
        m_now.entries.push_back(e);
        return static_cast<uint32_t>(m_now.entries.size() - 1);
    }

    // The game keeps its coordinates small: now and then it moves their origin, and everything's position with it. The
    // step most of the meshes took since the last frame (those there is one of), or false when they do not agree on one.
    bool common_step(double out[3]) {
        std::vector<std::pair<uint64_t, uint32_t>> now, then;
        const auto single = [](const Frame& f, std::vector<std::pair<uint64_t, uint32_t>>& list) {
            for (uint32_t i = 0; i < f.entries.size(); ++i) list.push_back({f.entries[i].mesh, i});
            std::sort(list.begin(), list.end());
            size_t kept = 0;
            for (size_t i = 0; i < list.size(); ++i) {
                const bool alone = (i == 0 || list[i - 1].first != list[i].first) &&
                                   (i + 1 == list.size() || list[i + 1].first != list[i].first);
                if (alone) list[kept++] = list[i]; // (never past i: list[i - 1] may be overwritten only by an equal key)
            }
            list.resize(kept);
        };
        single(m_now, now);
        single(m_then, then);
        std::vector<std::array<double, 3>> steps;
        for (size_t a = 0, b = 0; a < now.size() && b < then.size();) {
            if (now[a].first < then[b].first) ++a;
            else if (then[b].first < now[a].first) ++b;
            else {
                const Entry &n = m_now.entries[now[a++].second], &t = m_then.entries[then[b++].second];
                steps.push_back({n.pos[0] - t.pos[0], n.pos[1] - t.pos[1], n.pos[2] - t.pos[2]});
            }
        }
        if (steps.size() < 3) return false;
        for (int i = 0; i < 3; ++i) { // the middle one of each axis
            const auto mid = steps.begin() + static_cast<ptrdiff_t>(steps.size() / 2);
            std::nth_element(steps.begin(), mid, steps.end(), [i](const auto& x, const auto& y) { return x[i] < y[i]; });
            out[i] = (*mid)[i];
        }
        const auto agree = std::count_if(steps.begin(), steps.end(), [&](const auto& s) {
            return std::fabs(s[0] - out[0]) + std::fabs(s[1] - out[1]) + std::fabs(s[2] - out[2]) < 0.01;
        });
        return agree * 2 > static_cast<ptrdiff_t>(steps.size());
    }

    // The last frame, as if the origin had been where it is now.
    void move_last_frame(const double step[3]) {
        for (Entry& e : m_then.entries) {
            float* m = m_then.data.data() + e.offset;
            for (int i = 0; i < 3; ++i) e.pos[i] += step[i];
            if (e.floats == 16) {
                for (int i = 0; i < 3; ++i) m[12 + i] = static_cast<float>(m[12 + i] + step[i]);
            } else { // bones: rows of three
                for (uint32_t r = 0; r * 4 + 3 < e.floats; ++r) m[r * 4 + 3] = static_cast<float>(m[r * 4 + 3] + step[r % 3]);
            }
        }
    }

    void match() {
        m_order.clear();
        for (uint32_t i = 0; i < m_now.entries.size(); ++i) m_order.push_back({m_now.entries[i].mesh, i});
        std::sort(m_order.begin(), m_order.end());
        size_t t = 0;
        for (size_t a = 0; a < m_order.size();) {
            const uint64_t mesh = m_order[a].first;
            size_t b = a;
            while (b < m_order.size() && m_order[b].first == mesh) ++b;
            while (t < m_then_order.size() && m_then_order[t].first < mesh) ++t;
            size_t u = t;
            while (u < m_then_order.size() && m_then_order[u].first == mesh) ++u;
            pair(a, b, t, u);
            t = u;
            a = b;
        }
    }

    // The matrices it was drawn with a frame ago, or null: it was not there.
    const float* before(uint32_t index) const {
        const Entry& e = m_now.entries[index];
        return e.then < 0 ? nullptr : m_then.data.data() + m_then.entries[static_cast<size_t>(e.then)].offset;
    }
    const float* now(uint32_t index) const { return m_now.data.data() + m_now.entries[index].offset; }

    void next_frame() { // after match()
        std::swap(m_now, m_then);
        std::swap(m_order, m_then_order);
        m_now.clear();
        m_order.clear();
    }
    void forget() {
        m_now.clear();
        m_then.clear();
        m_order.clear();
        m_then_order.clear();
    }

private:
    struct Entry {
        uint64_t mesh = 0;
        double pos[3] = {};
        double step[3] = {}; // how it moved to get there
        uint32_t offset = 0, floats = 0;
        int32_t then = -1;
    };
    struct Frame {
        std::vector<Entry> entries;
        std::vector<float> data;
        void clear() {
            entries.clear();
            data.clear();
        }
    };

    // Squared metres between where `n` is and where `then` was heading; not being paired costs the reach.
    double cost(const Entry& n, int32_t then) const {
        constexpr double kAlone = kReach * kReach;
        if (then < 0) return kAlone;
        const Entry& t = m_then.entries[static_cast<size_t>(then)];
        if (t.floats != n.floats) return 1e9;
        double d2 = 0.0;
        for (int i = 0; i < 3; ++i) {
            const double d = n.pos[i] - (t.pos[i] + t.step[i]);
            d2 += d * d;
        }
        return d2 < kAlone ? d2 : 1e9;
    }

    void pair(size_t a, size_t b, size_t t, size_t u) {
        const size_t rows = b - a, there = u - t;
        if (rows <= 48 && there <= 48) assign(a, rows, t, there);
        else nearest(a, b, t, u);
        for (size_t i = a; i < b; ++i) {
            Entry& n = m_now.entries[m_order[i].second];
            if (n.then < 0) continue;
            for (int k = 0; k < 3; ++k) n.step[k] = n.pos[k] - m_then.entries[static_cast<size_t>(n.then)].pos[k];
        }
    }

    void nearest(size_t a, size_t b, size_t t, size_t u) {
        m_free.clear();
        for (size_t k = t; k < u; ++k) m_free.push_back(static_cast<int32_t>(m_then_order[k].second));
        for (size_t i = a; i < b; ++i) {
            Entry& n = m_now.entries[m_order[i].second];
            size_t best = m_free.size();
            double least = cost(n, -1);
            for (size_t k = 0; k < m_free.size(); ++k)
                if (const double c = cost(n, m_free[k]); c < least) {
                    least = c;
                    best = k;
                }
            n.then = -1;
            if (best < m_free.size()) {
                n.then = m_free[best];
                m_free.erase(m_free.begin() + static_cast<ptrdiff_t>(best));
            }
        }
    }

    // The least sum of costs (the Hungarian method, with potentials): columns are the last frame's, then "alone" for each row.
    void assign(size_t a, size_t rows, size_t t, size_t there) {
        const size_t cols = there + rows;
        const auto then_of = [&](size_t col) {
            return col <= there ? static_cast<int32_t>(m_then_order[t + col - 1].second) : -1;
        };
        m_u.assign(rows + 1, 0.0);
        m_v.assign(cols + 1, 0.0);
        m_row_of.assign(cols + 1, 0);
        m_way.assign(cols + 1, 0);
        for (size_t i = 1; i <= rows; ++i) {
            m_row_of[0] = i;
            size_t at = 0;
            m_least.assign(cols + 1, 1e90);
            m_used.assign(cols + 1, 0);
            do {
                m_used[at] = 1;
                const size_t row = m_row_of[at];
                const Entry& n = m_now.entries[m_order[a + row - 1].second];
                double delta = 1e90;
                size_t next = 0;
                for (size_t c = 1; c <= cols; ++c) {
                    if (m_used[c]) continue;
                    const double reduced = cost(n, then_of(c)) - m_u[row] - m_v[c];
                    if (reduced < m_least[c]) {
                        m_least[c] = reduced;
                        m_way[c] = at;
                    }
                    if (m_least[c] < delta) {
                        delta = m_least[c];
                        next = c;
                    }
                }
                for (size_t c = 0; c <= cols; ++c) {
                    if (m_used[c]) {
                        m_u[m_row_of[c]] += delta;
                        m_v[c] -= delta;
                    } else {
                        m_least[c] -= delta;
                    }
                }
                at = next;
            } while (m_row_of[at] != 0);
            do {
                const size_t before = m_way[at];
                m_row_of[at] = m_row_of[before];
                at = before;
            } while (at);
        }
        for (size_t c = 1; c <= cols; ++c)
            if (m_row_of[c]) m_now.entries[m_order[a + m_row_of[c] - 1].second].then = then_of(c);
    }

    Frame m_now, m_then;
    std::vector<std::pair<uint64_t, uint32_t>> m_order, m_then_order; // mesh, entry
    std::vector<int32_t> m_free;
    std::vector<double> m_u, m_v, m_least; // assign()'s
    std::vector<size_t> m_row_of, m_way;
    std::vector<uint8_t> m_used;
};

// The constants of the passes that make the vectors. Clip space here has depth 0..w and Y up, pixels have Y down.
struct CameraConstants {
    float then_from_now[16];
    float view[4];   // the game's viewport in render pixels: left, top, width, height
    float jitter[4]; // xy: render pixels
};
struct MoverConstants {
    float now[16], then[16]; // a rigid mesh: model to clip; a skinned one: world less the eye to clip
    float view[4];
};
constexpr uint32_t kBoneRows = 192; // of vec4
struct SkinnedConstants {
    MoverConstants m;
    float now_rows[kBoneRows * 4], then_rows[kBoneRows * 4];
};

inline constexpr const char* kCameraMotionPS = R"(
    cbuffer MotionCB : register(b0) {
        float4 then_from_now[4]; // clip space now -> then
        float4 view;             // the game's viewport: left, top, width, height
        float4 jitter;           // xy: the frame's offset
    };
    Texture2D depth_tex : register(t0);
    struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
    float4 main(VSOut i) : SV_TARGET {
        float2 p = i.pos.xy - jitter.xy;
        float d = depth_tex.Load(int3(int2(i.pos.xy), 0)).r;
        float2 ndc = float2((p.x - view.x) / view.z * 2.0f - 1.0f, 1.0f - (p.y - view.y) / view.w * 2.0f);
        float4 t = then_from_now[0] * ndc.x + then_from_now[1] * ndc.y + then_from_now[2] * d + then_from_now[3];
        float2 motion = float2(0.0f, 0.0f);
        if (t.w > 0.0f) motion = (t.xy / t.w - ndc) * float2(0.5f, -0.5f) * view.zw;
        return float4(motion, 0.0f, 0.0f);
    }
)";

inline constexpr const char* kDepthCopyPS = R"(
    Texture2D depth_tex : register(t0);
    struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
    float4 main(VSOut i) : SV_TARGET { return float4(depth_tex.Load(int3(int2(i.pos.xy), 0)).r, 0.0f, 0.0f, 0.0f); }
)";

// Defines before it: POSITION_T, and BONES_T and WEIGHTS_T for a skinned mesh (int4, uint4 or float4); ATTR(n) (Vulkan's
// location or nothing). The positions are 1 / 32767ths and the weights 1 / 65535ths, as in the game's shaders.
inline constexpr const char* kMoverVS = R"(
    cbuffer MoverCB : register(b0) {
        float4 now_vp[4];
        float4 then_vp[4];
        float4 view;
#ifdef BONES_T
        float4 now_rows[192];
        float4 then_rows[192];
#endif
    };
    struct VSIn {
        ATTR(0) POSITION_T pos : TEXCOORD0;
#ifdef BONES_T
        ATTR(1) BONES_T bones : TEXCOORD1;
        ATTR(2) WEIGHTS_T weights : TEXCOORD2;
#endif
    };
    struct VSOut { float4 pos : SV_POSITION; float3 now : TEXCOORD0; float3 then : TEXCOORD1; };
    VSOut main(VSIn i) {
        float4 q = float4(float3(i.pos.xyz) * (1.0f / 32767.0f), 1.0f);
        float4 a = q, b = q;
#ifdef BONES_T
        float4 w = float4(i.weights) * (1.0f / 65535.0f);
        int4 k = int4(i.bones) * 3;
        float4 r0 = now_rows[k.x] * w.x + now_rows[k.y] * w.y + now_rows[k.z] * w.z + now_rows[k.w] * w.w;
        float4 r1 = now_rows[k.x + 1] * w.x + now_rows[k.y + 1] * w.y + now_rows[k.z + 1] * w.z + now_rows[k.w + 1] * w.w;
        float4 r2 = now_rows[k.x + 2] * w.x + now_rows[k.y + 2] * w.y + now_rows[k.z + 2] * w.z + now_rows[k.w + 2] * w.w;
        a = float4(dot(q, r0), dot(q, r1), dot(q, r2), 1.0f);
        r0 = then_rows[k.x] * w.x + then_rows[k.y] * w.y + then_rows[k.z] * w.z + then_rows[k.w] * w.w;
        r1 = then_rows[k.x + 1] * w.x + then_rows[k.y + 1] * w.y + then_rows[k.z + 1] * w.z + then_rows[k.w + 1] * w.w;
        r2 = then_rows[k.x + 2] * w.x + then_rows[k.y + 2] * w.y + then_rows[k.z + 2] * w.z + then_rows[k.w + 2] * w.w;
        b = float4(dot(q, r0), dot(q, r1), dot(q, r2), 1.0f);
#endif
        float4 now = now_vp[0] * a.x + now_vp[1] * a.y + now_vp[2] * a.z + now_vp[3];
        float4 then = then_vp[0] * b.x + then_vp[1] * b.y + then_vp[2] * b.z + then_vp[3];
        VSOut o;
        o.pos = now;
        o.now = now.xyw;
        o.then = then.xyw;
        return o;
    }
)";

// Only where this surface is the one the picture shows: not behind something, not a cut-out texel's hole.
inline constexpr const char* kMoverPS = R"(
    cbuffer MoverCB : register(b0) {
        float4 now_vp[4];
        float4 then_vp[4];
        float4 view;
    };
    Texture2D depth_tex : register(t0);
    struct VSOut { float4 pos : SV_POSITION; float3 now : TEXCOORD0; float3 then : TEXCOORD1; };
    float4 main(VSOut i) : SV_TARGET {
        float d = depth_tex.Load(int3(int2(i.pos.xy), 0)).r;
        if (abs(i.pos.z - d) > max((1.0f - d) * 2e-3f, 2e-6f) || i.then.z <= 0.0f || i.now.z <= 0.0f) discard;
        float2 motion = (i.then.xy / i.then.z - i.now.xy / i.now.z) * float2(0.5f, -0.5f) * view.zw;
        return float4(motion, 0.0f, 0.0f);
    }
)";

} // namespace lcs::graphics::fsr
