#pragma once

#include "graphics/fsr/motion.h"
#include "graphics/shader_compiler.h"

#include <chrono>
#include <cstdint>
#include <vector>

// One frame of the 3D scene as FSR 3.1 / 4.1 need it, gathered from the game's draws; both renderers feed one of these and
// draw its passes (motion.h).
namespace lcs::graphics::fsr {

// Where a program keeps its matrices and the inputs of a mesh that can move by itself.
struct ProgramInfo {
    static constexpr uint32_t kNone = UINT32_MAX;
    uint32_t view_projection = kNone, view = kNone, projection = kNone; // offsets in its uniforms
    uint32_t transform = kNone, bones = kNone;
    int32_t position_at = -1, bones_at = -1, weights_at = -1;           // attribute locations
    bool mover() const { return position_at >= 0 && projection != kNone && (transform != kNone || skinned()); }
    bool has_camera() const { return view_projection != kNone || (view != kNone && projection != kNone); }
    bool skinned() const { return bones != kNone && bones_at >= 0 && weights_at >= 0; }

    static ProgramInfo of(const TranslatedProgramHLSL& p) {
        ProgramInfo i;
        for (const UniformMemberLayout& u : p.uniforms) {
            if (u.name == "vc_scn_mat4_view_projection") i.view_projection = u.byte_offset;
            else if (u.name == "vc_scn_mat4_view") i.view = u.byte_offset;
            else if (u.name == "vc_scn_mat4_projection") i.projection = u.byte_offset;
            else if (u.name == "vc_ins_mat4_transform") i.transform = u.byte_offset;
            else if (u.name == "vc_ins_mat4_transforms") i.bones = u.byte_offset;
        }
        for (const AttribLayout& a : p.attribs) {
            if (a.name == "in_position") i.position_at = a.location;
            else if (a.name == "in_texcoord1") i.bones_at = a.location;
            else if (a.name == "in_texcoord2") i.weights_at = a.location;
        }
        return i;
    }
};

// The same mesh has the same name in every frame: its vertex and index buffers, and where in them it is.
inline uint64_t mesh_name(uint32_t vertices, uint64_t vertices_at, uint32_t indices, uint64_t indices_at, uint32_t count) {
    uint64_t h = 14695981039346656037ULL;
    for (const uint64_t v : {uint64_t{vertices}, vertices_at, uint64_t{indices}, indices_at, uint64_t{count}}) {
        h = (h ^ v) * 1099511628211ULL;
        h ^= h >> 32;
    }
    return h;
}

class SceneMotion {
public:
    static constexpr int32_t kNotAMover = -1;

    // A new frame's scene. `view`: filled in by the first camera seen.
    void begin(uint32_t width, uint32_t height, int quality) {
        if (width != m_width || height != m_height) forget();
        m_width = width;
        m_height = height;
        m_jitter = jitter_of(m_frame++, quality);
        m_now = {};
        m_world = false;
    }
    void forget() {
        m_history.forget();
        m_then = {};
    }
    Jitter jitter() const { return m_jitter; }
    bool has_camera() const { return m_now.valid; }

    // Every draw of the scene that writes depth. `viewport`: where it draws, render pixels without the offset. The index
    // of a mesh that may move by itself, for mover(); `mesh` names it from frame to frame.
    int32_t draw(const ProgramInfo& p, const uint8_t* uniforms, uint32_t bytes, const float viewport[4], uint64_t mesh) {
        if (!uniforms) return kNotAMover;
        const auto at = [&](uint32_t offset, uint32_t size) {
            return offset != ProgramInfo::kNone && offset + size <= bytes ? reinterpret_cast<const float*>(uniforms + offset) : nullptr;
        };
        if (!m_world) { // the world's camera is the frame's; a model's until one is seen
            const float* vp = at(p.view_projection, 64);
            const float *v = at(p.view, 64), *proj = at(p.projection, 64);
            if (vp || (!m_now.valid && v && proj)) {
                const Camera c = Camera::from(vp ? Mat4::from(vp) : Mat4::from(proj) * Mat4::from(v));
                if (Lens lens; lens_of(c, lens)) {
                    m_now = c;
                    m_lens = lens;
                    m_world = vp != nullptr;
                    std::copy_n(viewport, 4, m_view);
                }
            }
        }
        if (!p.mover()) return kNotAMover;
        if (p.skinned()) {
            const float* rows = at(p.bones, kBoneRows * 16);
            if (!rows) return kNotAMover;
            const double pos[3] = {rows[3], rows[7], rows[11]};
            return static_cast<int32_t>(m_history.add(mesh, pos, rows, kBoneRows * 4));
        }
        const float* m = at(p.transform, 64);
        if (!m) return kNotAMover;
        const double pos[3] = {m[12], m[13], m[14]};
        return static_cast<int32_t>(m_history.add(mesh, pos, m, 16));
    }

    // The scene is complete. False: it had no camera (a menu), there is nothing to work out.
    bool finish() {
        if (!m_now.valid) {
            forget();
            return false;
        }
        m_cut = is_cut(m_now, m_then);
        if (double step[3]; m_cut && m_then.valid && m_history.common_step(step)) {
            const Camera then = m_then.moved(step);
            if (!is_cut(m_now, then)) {
                m_then = then;
                m_history.move_last_frame(step);
                m_cut = false;
            }
        }
        Mat4 inverse;
        if (!m_cut && invert(m_now.view_projection, inverse)) (m_then.view_projection * inverse).store(m_camera.then_from_now);
        else Mat4{}.store(m_camera.then_from_now);
        std::copy_n(m_view, 4, m_camera.view);
        m_camera.jitter[0] = m_jitter.x;
        m_camera.jitter[1] = m_jitter.y;
        m_history.match();
        Mat4 eye;
        for (int i = 0; i < 3; ++i) eye.m[12 + i] = m_now.eye[i];
        m_now_near = m_now.view_projection * eye;
        m_then_near = m_then.view_projection * eye;
        return true;
    }
    const CameraConstants& camera() const { return m_camera; }
    const Lens& lens() const { return m_lens; }
    bool cut() const { return m_cut; }

    // The constants of a mesh that moved since the last frame. False: it did not, or it was not there.
    bool mover(int32_t index, MoverConstants& out) const {
        const float *now = m_history.now(static_cast<uint32_t>(index)), *then = m_history.before(static_cast<uint32_t>(index));
        if (m_cut || !then || std::memcmp(now, then, 64) == 0) return false;
        (m_now.view_projection * Mat4::from(now)).store(out.now);
        (m_then.view_projection * Mat4::from(then)).store(out.then);
        std::copy_n(m_view, 4, out.view);
        return true;
    }
    bool mover(int32_t index, SkinnedConstants& out) const {
        const float *now = m_history.now(static_cast<uint32_t>(index)), *then = m_history.before(static_cast<uint32_t>(index));
        if (m_cut || !then || std::memcmp(now, then, kBoneRows * 16) == 0) return false;
        m_now_near.store(out.m.now);
        m_then_near.store(out.m.then);
        std::copy_n(m_view, 4, out.m.view);
        const auto shift = [&](const float* rows, float* to) { // positions from the eye: small numbers, exact ones
            std::copy_n(rows, kBoneRows * 4, to);
            for (uint32_t r = 0; r < kBoneRows; ++r)
                to[r * 4 + 3] = static_cast<float>(static_cast<double>(rows[r * 4 + 3]) - m_now.eye[r % 3]);
        };
        shift(now, out.now_rows);
        shift(then, out.then_rows);
        return true;
    }

    // This frame becomes the last one. Milliseconds since the one before.
    float end() {
        m_then = m_now;
        m_history.next_frame();
        const auto now = std::chrono::steady_clock::now();
        const float ms = std::chrono::duration<float, std::milli>(now - m_ended).count();
        m_ended = now;
        return std::clamp(ms, 1.0f, 100.0f);
    }

private:
    uint64_t m_frame = 0;
    uint32_t m_width = 0, m_height = 0;
    Jitter m_jitter;
    Camera m_now, m_then;
    bool m_world = false, m_cut = true;
    Lens m_lens;
    float m_view[4] = {};
    CameraConstants m_camera{};
    Mat4 m_now_near, m_then_near;
    MoverHistory m_history;
    std::chrono::steady_clock::time_point m_ended{};
};

} // namespace lcs::graphics::fsr
