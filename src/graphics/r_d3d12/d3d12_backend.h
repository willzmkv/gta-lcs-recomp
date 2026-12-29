#pragma once

#include "graphics/gfx_types.h"
#include "graphics/render_bridge.h"
#include "graphics/shader_compiler.h"
#include "graphics/texture_pipeline.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace lcs::graphics::d3d12 {

using D3D12RenderState = gfx::RenderState;
using D3D12VertexAttrDraw = gfx::VertexAttrDraw;
using D3D12FastAttrRef = GLFastAttrRef;
using D3D12FastVaoLayout = gfx::FastVaoLayout;
using D3D12FastEboRef = gfx::FastEboRef;

bool init_d3d12_device(void* native_window, uint32_t width, uint32_t height);
void resize_d3d12_swapchain(uint32_t width, uint32_t height);
void begin_d3d12_frame();
void clear_d3d12_targets(bool clear_color, const float color[4],
                         bool clear_depth, float depth,
                         bool clear_stencil, uint8_t stencil);
void set_d3d12_viewport(float x, float y, float width, float height, float min_depth, float max_depth);
void set_d3d12_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height);
void bind_d3d12_framebuffer(uint32_t fbo_id, uint32_t color_tex_id, uint32_t depth_tex_id,
                            uint32_t width, uint32_t height);
void set_d3d12_exposure(float light);
void set_d3d12_color_grading(float brightness_mul, float contrast_mul, float saturation_mul);
// Stochastic (hex-tiling) sampling: per-texture tag and global mode (0 off, 1 linear blend as in
// SkyGfx, 2 sharpened blend weights that keep more contrast).
void set_d3d12_texture_stochastic(uint32_t tex_id, bool enabled);
void set_d3d12_stochastic_mode(int mode);
// Maximum anisotropy for mipmapped textures (display.aniso: 0/1 = trilinear, 2..16).
void set_d3d12_anisotropy(int max_anisotropy);
// From the next frame on. `upscaler`: 0, or 3 / 4 for FSR 3.1 / 4.1, which take the place of the other two.
void set_d3d12_scene_quality(int msaa, int scale, int upscaler, int quality, float sharpness);
bool d3d12_upscaler_available(int upscaler); // render thread; the first question loads AMD's library
void set_d3d12_content_rect(int32_t x, int32_t y, int32_t width, int32_t height);
// Ends the 3D scene: what follows (the HUD) is drawn at the window's resolution, one sample per pixel.
void resolve_d3d12_scene();
void apply_d3d12_ps2_post_process(const Ps2PostProcessParams& params);
// Pre-HUD screen-space rain droplets (7 floats per drop: x, y, radius, alpha, trail, seed, tint).
void set_d3d12_rain_droplets(const float* packed_7f, size_t count);

bool register_d3d12_program(uint32_t prog_id, const TranslatedProgramHLSL& translated);
void unregister_d3d12_program(uint32_t prog_id);

// want_mips: build the full mip chain (the game samples it with a GL_*_MIPMAP_* filter).
void upload_d3d12_texture(uint32_t tex_id, uint32_t width, uint32_t height,
                          uint32_t format, uint32_t type, const void* pixels, bool want_mips = false);
// rgba_pixels holds mip_levels packed levels (lcs::graphics::build_mip_chain).
void upload_d3d12_texture_rgba8(uint32_t tex_id, uint32_t width, uint32_t height,
                                std::vector<uint8_t>&& rgba_pixels, uint32_t mip_levels = 1);
void update_d3d12_texture_sub(uint32_t tex_id, int32_t xoffset, int32_t yoffset,
                              uint32_t width, uint32_t height,
                              uint32_t format, uint32_t type, const void* pixels);
void set_d3d12_texture_param(uint32_t tex_id, uint32_t pname, int32_t param);
void delete_d3d12_texture(uint32_t tex_id);
// Uploads the result of an asynchronous TextureJob (texture_pipeline.h) once it finishes.
void upload_d3d12_texture_async(uint32_t tex_id, std::shared_ptr<lcs::graphics::TextureJob> job);

void draw_d3d12(uint32_t prog_id,
                const D3D12RenderState& state,
                uint32_t gl_mode,
                uint32_t first_vertex,
                uint32_t count,
                bool indexed,
                uint32_t index_type,
                const void* index_ptr,
                size_t index_available_bytes,
                const uint8_t* uniform_data,
                uint32_t uniform_size,
                const uint32_t bound_textures[8],
                uint32_t active_attrib_mask,
                const D3D12VertexAttrDraw attribs[16]);

void wait_d3d12_frame_latency();
void end_d3d12_frame_and_present(uint32_t sync_interval = 1);
void set_d3d12_loading_bar(bool active, float progress);
void present_d3d12_loading_bar(float progress);
void set_d3d12_video_frame(uint32_t width, uint32_t height, const void* rgba_pixels);
void clear_d3d12_video_frame();
void shutdown_d3d12();
bool is_d3d12_initialized();
bool is_d3d12_device_lost(); // the GPU stopped answering: the game is closing
void set_d3d12_screenshot_request(const char* filepath);
// Copies the frame drawn so far (the 3D scene when called before the game's HUD) for a thumbnail.
// The copy is read back asynchronously and handed to `done`, box-filtered down to out_w x out_h
// RGBA, on the render thread once the GPU has finished it. One capture at a time: false while one
// is pending or when nothing can be copied now.
// Runs every frame right before the menus are drawn over the finished game frame (captures that must
// leave out the port's own overlays, such as subtitles, call capture_d3d12_thumbnail from here).
void set_d3d12_pre_overlay_hook(std::function<void()> hook);
bool capture_d3d12_thumbnail(uint32_t out_w, uint32_t out_h,
                             std::function<void(std::vector<uint8_t>&&, uint32_t, uint32_t)> done);

void draw_d3d12_fast(
    uint32_t prog_id,
    const D3D12RenderState& state,
    uint32_t gl_mode,
    uint32_t first_vertex,
    uint32_t count,
    bool indexed,
    uint32_t index_type,
    const D3D12FastEboRef& ebo,
    const uint8_t* uniform_data,
    uint32_t uniform_bytes,
    uint64_t uniform_version,
    const uint32_t bound_tex_ids[8],
    uint32_t active_attr_mask,
    const D3D12FastAttrRef attrs[16],
    const D3D12FastVaoLayout* vao_hint = nullptr,
    uint32_t eff_uniform_bytes = 0);

void notify_d3d12_buffer_deleted(uint32_t buf_id);

} // namespace lcs::graphics::d3d12
