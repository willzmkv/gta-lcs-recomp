#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace lcs::game {

// The world's pieces keep their corners in 16 bits, each piece in its own scale, so two neighbours round the edge they
// share to different places and the sky shows through as a dotted line. widen_mesh_borders pushes the open edges of a
// piece outwards by `steps` of those 16-bit units, along its own surface: neighbours overlap by a few millimetres.
// scale: the piece's size in metres per axis (a corner is scale * value / 32767). Edges inside the piece do not move.
class MeshBorders {
public:
    // Returns how many corners moved.
    uint32_t widen(uint8_t* vertices, size_t bytes, uint32_t stride, uint32_t offset, const uint16_t* indices,
                   size_t index_count, const float scale[3], float steps) {
        if (stride < 6 || bytes < offset + 6u || steps <= 0.0f) return 0;
        const uint32_t count = static_cast<uint32_t>((bytes - offset - 6u) / stride + 1u);
        const size_t tris = index_count / 3;
        float unit = 0.0f;
        for (int k = 0; k < 3; ++k) {
            if (!(scale[k] > 0.0f)) return 0;
            unit = std::max(unit, scale[k]);
        }

        // Corners at the same place are one, whatever their texture or colour.
        m_weld.assign(count, kNone);
        m_places.clear();
        reset(m_place_table, count);
        for (size_t i = 0; i < tris * 3; ++i) {
            const uint32_t v = indices[i];
            if (v >= count) return 0;
            if (m_weld[v] != kNone) continue;
            int16_t p[3];
            std::memcpy(p, vertices + offset + static_cast<size_t>(v) * stride, 6);
            const uint64_t key = (static_cast<uint64_t>(static_cast<uint16_t>(p[0])) << 32) |
                                 (static_cast<uint64_t>(static_cast<uint16_t>(p[1])) << 16) | static_cast<uint16_t>(p[2]);
            Slot& s = find(m_place_table, key);
            if (s.value == kNone) {
                s = {key, static_cast<uint32_t>(m_places.size())};
                m_places.push_back({{p[0] * scale[0] / unit, p[1] * scale[1] / unit, p[2] * scale[2] / unit}, {}, 0});
            }
            m_weld[v] = s.value;
        }

        // An edge with a triangle on one side only is a border.
        reset(m_edge_table, tris * 3);
        auto edge_key = [](uint32_t a, uint32_t b) { return (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b); };
        for (size_t t = 0; t < tris; ++t) {
            uint32_t w[3];
            if (!corners(indices + t * 3, w)) continue;
            for (int e = 0; e < 3; ++e) {
                Slot& s = find(m_edge_table, edge_key(w[e], w[(e + 1) % 3]));
                s = {edge_key(w[e], w[(e + 1) % 3]), s.value == kNone ? 1u : s.value + 1u};
            }
        }
        for (size_t t = 0; t < tris; ++t) {
            uint32_t w[3];
            if (!corners(indices + t * 3, w)) continue;
            for (int e = 0; e < 3; ++e) {
                const uint32_t a = w[e], b = w[(e + 1) % 3];
                if (find(m_edge_table, edge_key(a, b)).value != 1u) continue;
                add_border(m_places[a], m_places[b], m_places[w[(e + 2) % 3]]);
            }
        }

        uint32_t moved = 0;
        for (uint32_t v = 0; v < count; ++v) {
            if (m_weld[v] == kNone) continue;
            const Place& pl = m_places[m_weld[v]];
            if (pl.borders == 0) continue;
            // Two borders meet: far enough along the sum to clear both (a miter), at most three times the push.
            const float len2 = dot(pl.out, pl.out);
            if (len2 < 0.02f) continue;
            const float push = steps * std::min(static_cast<float>(pl.borders) / len2, 3.0f / std::sqrt(len2));
            uint8_t* at = vertices + offset + static_cast<size_t>(v) * stride;
            int16_t p[3];
            std::memcpy(p, at, 6);
            for (int k = 0; k < 3; ++k) {
                const float to = static_cast<float>(p[k]) + pl.out[k] * push * unit / scale[k];
                p[k] = static_cast<int16_t>(std::lround(std::clamp(to, -32768.0f, 32767.0f)));
            }
            std::memcpy(at, p, 6);
            ++moved;
        }
        return moved;
    }

private:
    static constexpr uint32_t kNone = 0xffffffffu;
    struct Place { float at[3]; float out[3]; uint32_t borders; };
    struct Slot { uint64_t key; uint32_t value; };

    static float dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

    bool corners(const uint16_t* i, uint32_t w[3]) const {
        for (int k = 0; k < 3; ++k) w[k] = m_weld[i[k]];
        return w[0] != w[1] && w[1] != w[2] && w[0] != w[2];
    }

    // The unit direction out of the triangle a, b, c through its edge ab.
    static void add_border(Place& a, Place& b, const Place& c) {
        float ab[3], ca[3];
        for (int k = 0; k < 3; ++k) {
            ab[k] = b.at[k] - a.at[k];
            ca[k] = a.at[k] - c.at[k];
        }
        const float along = dot(ca, ab) / std::max(dot(ab, ab), 1e-6f);
        float out[3];
        for (int k = 0; k < 3; ++k) out[k] = ca[k] - ab[k] * along;
        const float len = std::sqrt(dot(out, out));
        if (len < 0.5f) return; // a sliver: no direction to trust
        for (int k = 0; k < 3; ++k) {
            a.out[k] += out[k] / len;
            b.out[k] += out[k] / len;
        }
        ++a.borders;
        ++b.borders;
    }

    static void reset(std::vector<Slot>& table, size_t entries) {
        size_t size = 64;
        while (size < entries * 2) size *= 2;
        table.assign(size, Slot{0, kNone});
    }
    static Slot& find(std::vector<Slot>& table, uint64_t key) {
        const size_t mask = table.size() - 1;
        size_t i = static_cast<size_t>((key * 0x9e3779b97f4a7c15ULL) >> 32) & mask;
        while (table[i].value != kNone && table[i].key != key) i = (i + 1) & mask;
        return table[i];
    }

    std::vector<uint32_t> m_weld;
    std::vector<Place> m_places;
    std::vector<Slot> m_place_table, m_edge_table;
};

} // namespace lcs::game
