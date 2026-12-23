#pragma once

#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>

// Draw state and buffer references the render bridge hands to either rendering backend.
namespace lcs::graphics::gfx {

struct RenderState {
    bool blend_enabled = false;
    uint32_t blend_src_rgb = 1;       // GL_ONE
    uint32_t blend_dst_rgb = 0;       // GL_ZERO
    uint32_t blend_src_alpha = 1;     // GL_ONE
    uint32_t blend_dst_alpha = 0;     // GL_ZERO
    uint32_t blend_eq_rgb = 0x8006;   // GL_FUNC_ADD
    uint32_t blend_eq_alpha = 0x8006; // GL_FUNC_ADD

    bool depth_test = false;
    bool depth_write = true;
    uint32_t depth_func = 0x0201;     // GL_LESS

    bool stencil_enable = false;
    uint32_t stencil_func = 0x0207;   // GL_ALWAYS
    uint8_t stencil_ref = 0;
    uint8_t stencil_read_mask = 0xFF;
    uint8_t stencil_write_mask = 0xFF;
    uint32_t stencil_sfail = 0x1E00;  // GL_KEEP
    uint32_t stencil_zfail = 0x1E00;  // GL_KEEP
    uint32_t stencil_zpass = 0x1E00;  // GL_KEEP

    bool cull_enabled = false;
    uint32_t cull_mode = 0x0405;      // GL_BACK
    uint32_t front_face = 0x0901;     // GL_CCW

    bool scissor_enabled = false;
    uint8_t color_mask = 0xF;
    bool polygon_offset_fill = false;
    float polygon_offset_factor = 0.0f;
    float polygon_offset_units = 0.0f;
};

struct VertexAttrDraw {
    int32_t size = 4;
    uint32_t type = 0x1406; // GL_FLOAT
    bool normalized = false;
    int32_t stride = 0;
    const void* base_ptr = nullptr;
    size_t available_bytes = 0;
    float default_val[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};

struct FastVaoLayout {
    uint32_t vao_id = 0;
    uint64_t vao_gen = 0;
    uint64_t default_attr_seq = 0;
    uint64_t state_seq = 0;
};

struct FastEboRef {
    uint32_t ebo_id = 0;
    uint64_t ebo_version = 0;
    uint32_t ebo_mutations = 0;
    const uint8_t* ebo_data = nullptr;
    size_t ebo_size = 0;
    uint64_t index_byte_offset = 0;
};

// The loading screen: a thin bar low on a black screen. Both renderers fill these rectangles in this order.
struct LoadingBarRect {
    int32_t x, y, w, h;
    float color[4];
};
inline std::array<LoadingBarRect, 2> loading_bar_rects(uint32_t width, uint32_t height, float progress) {
    const int32_t w = static_cast<int32_t>(width) * 2 / 5, h = std::max(4, static_cast<int32_t>(height) / 180);
    const int32_t x = (static_cast<int32_t>(width) - w) / 2, y = static_cast<int32_t>(height) * 9 / 10;
    const int32_t done = static_cast<int32_t>(static_cast<float>(w) * std::clamp(progress, 0.0f, 1.0f));
    return {{{x, y, w, h, {0.16f, 0.16f, 0.16f, 1.0f}}, {x, y, done, h, {0.92f, 0.92f, 0.92f, 1.0f}}}};
}

} // namespace lcs::graphics::gfx
