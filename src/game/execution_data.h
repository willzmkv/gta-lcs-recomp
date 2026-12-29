// Executions: the files of the player's own copy of the mod, read as they are (tests/test_execution_data.cpp).
//   *.ifp   ANP3, GTA: San Andreas' animation file: rotations of 1/4096, times of 1/60 s, bones by tag
//   *.root  MHR1: how far the ped's root goes over the ground (right, forward), 30 times a second
//   *.ini   sections of key=value
#pragma once

#include "game/gore_math.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace lcs::game::execution {

using gore::Vec;

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};
struct Basis {
    Vec right{1, 0, 0}, up{0, 1, 0}, at{0, 0, 1};
    Vec out(Vec v) const { return right * v.x + up * v.y + at * v.z; }                 // from its space to the parent's
    Vec in(Vec v) const { return {gore::dot(v, right), gore::dot(v, up), gore::dot(v, at)}; }
};
inline Basis basis_of(Quat q) { // RenderWare's: each row is an axis
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n < 1e-6f) return {};
    q = {q.x / n, q.y / n, q.z / n, q.w / n};
    return {{1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y + q.w * q.z), 2 * (q.x * q.z - q.w * q.y)},
            {2 * (q.x * q.y - q.w * q.z), 1 - 2 * (q.x * q.x + q.z * q.z), 2 * (q.y * q.z + q.w * q.x)},
            {2 * (q.x * q.z + q.w * q.y), 2 * (q.y * q.z - q.w * q.x), 1 - 2 * (q.x * q.x + q.y * q.y)}};
}
inline Basis times(const Basis& local, const Basis& parent) {
    return {parent.out(local.right), parent.out(local.up), parent.out(local.at)};
}

// Two bones (a shoulder's, an elbow's) to a new place of the hand; the elbow stays on its side.
struct Arm {
    Vec elbow, hand;
};
inline Arm reach(Vec shoulder, Vec elbow, Vec hand, Vec target) {
    const float a = gore::length(elbow - shoulder), b = gore::length(hand - elbow);
    const Vec n = gore::unit(target - shoulder, gore::unit(hand - shoulder, {0, 0, 1}));
    const float d = std::clamp(gore::length(target - shoulder), std::fabs(a - b) + 1e-3f, a + b - 1e-3f);
    const Vec side = elbow - shoulder, across = gore::unit(side - n * gore::dot(side, n), {0, 0, 1});
    const float x = (a * a - b * b + d * d) / (2 * d);
    return {shoulder + n * x + across * std::sqrt(std::max(0.0f, a * a - x * x)), shoulder + n * d};
}
// The shortest turn that takes direction `from` to `to` (unit vectors), applied to v.
inline Vec turn_onto(Vec v, Vec from, Vec to) {
    const Vec axis = gore::cross(from, to);
    const float c = gore::dot(from, to);
    if (c < -0.9999f) return v;
    return v * c + gore::cross(axis, v) + axis * (gore::dot(axis, v) / (1 + c));
}

// *.hands, MHH2 or MHH4: 30 times a second, in the victim's starting space: five places along the victim the animation was made
// for, and for each hand of the attacker how firmly it holds on to the victim (0..1) and where it is.
struct Hold {
    Vec body[5]; // head, neck, two of the spine, the root
    float weight[2]{};
    Vec hand[2];
};

struct Key {
    float time = 0;
    Quat turn;
    float z = 0; // the root's height
    float x = 0, y = 0; // and where it has gone
};
struct Animation {
    std::map<int, std::vector<Key>> bones; // by tag
    std::vector<Vec> root;                 // 30 a second
    std::vector<Hold> holds;               // 30 a second; the attacker's only

    // The bone at `t` seconds; false: not in the animation.
    bool sample(int bone, float t, Key& out) const {
        const auto it = bones.find(bone);
        if (it == bones.end() || it->second.empty()) return false;
        const std::vector<Key>& k = it->second;
        size_t i = 0;
        while (i + 1 < k.size() && k[i + 1].time <= t) ++i;
        out = k[i];
        if (i + 1 == k.size() || t <= k[i].time) return true;
        const Key& n = k[i + 1];
        const float f = (t - k[i].time) / (n.time - k[i].time);
        const Quat a = k[i].turn, b = n.turn;
        const float s = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0 ? -f : f; // the short way round
        out.turn = {a.x * (1 - f) + b.x * s, a.y * (1 - f) + b.y * s, a.z * (1 - f) + b.z * s, a.w * (1 - f) + b.w * s};
        out.z = k[i].z * (1 - f) + n.z * f;
        out.x = k[i].x * (1 - f) + n.x * f;
        out.y = k[i].y * (1 - f) + n.y * f;
        return true;
    }
    Vec root_at(float t) const {
        if (root.empty()) return {};
        const float at = std::clamp(t * 30.0f, 0.0f, static_cast<float>(root.size() - 1));
        const size_t i = static_cast<size_t>(at), n = std::min(i + 1, root.size() - 1);
        return root[i] + (root[n] - root[i]) * (at - static_cast<float>(i));
    }
};
using Animations = std::map<std::string, Animation>;

// Reads forward and never past the end.
struct Reader {
    const std::string& data;
    size_t at = 0;
    bool ok = true;
    template <class T> T get() {
        T v{};
        if (!ok || data.size() - at < sizeof(T)) ok = false;
        else {
            std::memcpy(&v, data.data() + at, sizeof(T));
            at += sizeof(T);
        }
        return v;
    }
    std::string name() {
        if (!ok || data.size() - at < 24) {
            ok = false;
            return {};
        }
        std::string s(data, at, 24);
        at += 24;
        return s.substr(0, s.find('\0'));
    }
};

inline bool read_ifp(const std::string& data, Animations& out) {
    if (data.compare(0, 4, "ANP3") != 0) return false;
    Reader r{data, 8};
    r.name();
    const uint32_t count = r.get<uint32_t>();
    for (uint32_t a = 0; a < count && r.ok; ++a) {
        Animation& anim = out[r.name()];
        const uint32_t bones = r.get<uint32_t>();
        r.get<uint32_t>();
        r.get<uint32_t>();
        for (uint32_t b = 0; b < bones && r.ok; ++b) {
            r.name();
            const uint32_t type = r.get<uint32_t>(), frames = r.get<uint32_t>();
            const int tag = r.get<int32_t>();
            if (type != 3 && type != 4) return false;
            std::vector<Key> keys;
            for (uint32_t f = 0; f < frames && r.ok; ++f) {
                int16_t v[8] = {};
                for (uint32_t i = 0; i < (type == 4 ? 8u : 5u); ++i) v[i] = r.get<int16_t>();
                keys.push_back({v[4] / 60.0f, {v[0] / 4096.0f, v[1] / 4096.0f, v[2] / 4096.0f, v[3] / 4096.0f}, v[7] / 1024.0f, v[5] / 1024.0f, v[6] / 1024.0f});
            }
            anim.bones[tag] = std::move(keys);
        }
    }
    return r.ok;
}

inline bool read_root(const std::string& data, Animations& out) {
    if (data.compare(0, 4, "MHR1") != 0) return false;
    Reader r{data, 4};
    const uint32_t count = r.get<uint32_t>();
    for (uint32_t a = 0; a < count && r.ok; ++a) {
        Animation& anim = out[r.name()];
        const uint32_t frames = r.get<uint32_t>();
        r.get<float>();
        for (uint32_t f = 0; f < frames && r.ok; ++f) {
            const float x = r.get<float>(), y = r.get<float>();
            anim.root.push_back({x, y, 0});
        }
    }
    return r.ok;
}

inline bool read_hands(const std::string& data, Animations& out) {
    if (data.compare(0, 4, "MHH4") != 0 && data.compare(0, 4, "MHH2") != 0) return false;
    Reader r{data, 4};
    for (int i = 0; i < 40; ++i) r.get<float>(); // how thick that victim was, all round
    const uint32_t count = r.get<uint32_t>();
    for (uint32_t a = 0; a < count && r.ok; ++a) {
        Animation& anim = out[r.name()];
        const uint32_t frames = r.get<uint32_t>();
        r.get<float>();
        for (uint32_t f = 0; f < frames && r.ok; ++f) {
            float v[33];
            for (float& x : v) x = r.get<float>();
            Hold h;
            for (int i = 0; i < 5; ++i) h.body[i] = {v[i * 3], v[i * 3 + 1], v[i * 3 + 2]};
            for (int i = 0; i < 2; ++i) h.weight[i] = v[15 + i * 9], h.hand[i] = {v[21 + i * 9], v[22 + i * 9], v[23 + i * 9]};
            anim.holds.push_back(h);
        }
    }
    return r.ok;
}

using Section = std::map<std::string, std::string>;
using Ini = std::map<std::string, Section>; // section and key names in lower case

inline std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}
inline Ini read_ini(const std::string& text) {
    Ini out;
    std::string section;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (line[0] == '[') section = lower(line.substr(1, line.find(']') - 1));
        else if (eq != std::string::npos) out[section][lower(line.substr(0, eq))] = line.substr(eq + 1);
    }
    return out;
}
inline std::string text_of(const Section& s, const std::string& key) {
    const auto it = s.find(key);
    return it == s.end() ? std::string() : it->second;
}
inline std::vector<float> numbers_of(const std::string& text) {
    std::vector<float> out;
    const char* p = text.c_str();
    for (char* end = nullptr;; p = end) {
        const float v = std::strtof(p, &end);
        if (end == p) return out;
        out.push_back(v);
    }
}

// "0.57 a 24 blood x y z dx dy dz; ...": when, whose bone (attacker, victim), where and which way in the bone's space.
struct Burst {
    float time = 0;
    bool attacker = false;
    int bone = 0;
    Vec at, way;
};
inline std::vector<Burst> bursts_of(const std::string& text) {
    std::vector<Burst> out;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find(';', at);
        if (end == std::string::npos) end = text.size();
        Burst b;
        char who = 0, kind[16] = {};
        if (std::sscanf(text.substr(at, end - at).c_str(), " %f %c %d %15s %f %f %f %f %f %f", &b.time, &who, &b.bone, kind, &b.at.x,
                        &b.at.y, &b.at.z, &b.way.x, &b.way.y, &b.way.z) == 10 && !std::strcmp(kind, "blood")) {
            b.attacker = who == 'a';
            out.push_back(b);
        }
        at = end + 1;
    }
    return out;
}

// A PCM wave of 16 bits, one channel.
inline bool read_wav(const std::string& data, std::vector<int16_t>& samples, uint32_t& rate) {
    if (data.compare(0, 4, "RIFF") != 0 || data.compare(8, 4, "WAVE") != 0) return false;
    bool good = false;
    for (size_t at = 12; at + 8 <= data.size();) {
        uint32_t size = 0;
        std::memcpy(&size, data.data() + at + 4, 4);
        const size_t body = at + 8, have = std::min<size_t>(size, data.size() - body);
        if (data.compare(at, 4, "fmt ") == 0 && have >= 16) {
            uint16_t format[2], bits;
            std::memcpy(format, data.data() + body, 4);
            std::memcpy(&rate, data.data() + body + 4, 4);
            std::memcpy(&bits, data.data() + body + 14, 2);
            good = format[0] == 1 && format[1] == 1 && bits == 16 && rate > 0;
        } else if (data.compare(at, 4, "data") == 0) {
            samples.resize(have / 2);
            std::memcpy(samples.data(), data.data() + body, samples.size() * 2);
            return good;
        }
        at = body + have + (have & 1);
    }
    return false;
}

struct Shape { // a ped's own: each bone in its parent's space
    int count = 0;
    std::array<uint8_t, gore::kMaxBones> id{}, parent{};
    std::array<Vec, gore::kMaxBones> offset{};
    std::array<Basis, gore::kMaxBones> local{};
    int index(int tag) const {
        for (int i = 0; i < count; ++i)
            if (id[i] == tag) return i;
        return -1;
    }
};

} // namespace lcs::game::execution
