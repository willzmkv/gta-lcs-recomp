#pragma once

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

} // namespace lcs::graphics::gfx
