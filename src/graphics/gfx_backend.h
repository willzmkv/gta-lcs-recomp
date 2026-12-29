#pragma once

// One set of calls for whichever rendering backend is running (Direct3D 12 or Vulkan). Windows builds
// carry both and choose at start-up; a build with a single backend compiles to direct calls.

#include "graphics/gfx_types.h"
#include "graphics/render_bridge.h"
#include "graphics/texture_pipeline.h"

#if defined(LCS_ENABLE_D3D12)
#include "graphics/r_d3d12/d3d12_backend.h"
#endif
#if defined(LCS_ENABLE_VULKAN)
#include "graphics/r_vulkan/vulkan_backend.h"
#endif

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#if defined(LCS_ENABLE_D3D12) || defined(LCS_ENABLE_VULKAN)
#define LCS_HAS_GPU_BACKEND 1
#endif

namespace lcs::graphics::gfx {

#if defined(LCS_ENABLE_D3D12) && defined(LCS_ENABLE_VULKAN)
inline RenderBackend g_active_backend = RenderBackend::Direct3D12;
inline RenderBackend active_backend() { return g_active_backend; }
inline void select_backend(RenderBackend backend) { g_active_backend = backend; }
inline bool backend_available(RenderBackend) { return true; }
#define LCS_GFX_CALL(d3d12_call, vulkan_call) \
    do { \
        if (g_active_backend == RenderBackend::Vulkan) return vulkan::vulkan_call; \
        return d3d12::d3d12_call; \
    } while (0)
#elif defined(LCS_ENABLE_VULKAN)
constexpr RenderBackend active_backend() { return RenderBackend::Vulkan; }
inline void select_backend(RenderBackend) {}
constexpr bool backend_available(RenderBackend backend) { return backend == RenderBackend::Vulkan; }
#define LCS_GFX_CALL(d3d12_call, vulkan_call) return vulkan::vulkan_call
#elif defined(LCS_ENABLE_D3D12)
constexpr RenderBackend active_backend() { return RenderBackend::Direct3D12; }
inline void select_backend(RenderBackend) {}
constexpr bool backend_available(RenderBackend backend) { return backend == RenderBackend::Direct3D12; }
#define LCS_GFX_CALL(d3d12_call, vulkan_call) return d3d12::d3d12_call
#endif

inline const char* backend_name(RenderBackend backend) {
    return backend == RenderBackend::Vulkan ? "Vulkan" : "Direct3D 12";
}

#if defined(LCS_HAS_GPU_BACKEND)

inline bool init_device(void* window, uint32_t w, uint32_t h) {
    LCS_GFX_CALL(init_d3d12_device(window, w, h), init_vulkan_device(window, w, h));
}
inline void shutdown() { LCS_GFX_CALL(shutdown_d3d12(), shutdown_vulkan()); }
inline bool is_initialized() { LCS_GFX_CALL(is_d3d12_initialized(), is_vulkan_initialized()); }
// True when the game is closing because the GPU stopped answering.
inline bool device_lost() { LCS_GFX_CALL(is_d3d12_device_lost(), is_vulkan_device_lost()); }

inline void wait_frame_latency() { LCS_GFX_CALL(wait_d3d12_frame_latency(), wait_vulkan_frame_latency()); }
inline void begin_frame() { LCS_GFX_CALL(begin_d3d12_frame(), begin_vulkan_frame()); }
inline void end_frame_and_present(uint32_t sync_interval) {
    LCS_GFX_CALL(end_d3d12_frame_and_present(sync_interval), end_vulkan_frame_and_present(sync_interval));
}
inline void resize_swapchain(uint32_t w, uint32_t h) {
    LCS_GFX_CALL(resize_d3d12_swapchain(w, h), resize_vulkan_swapchain(w, h));
}

inline void set_video_frame(uint32_t w, uint32_t h, const void* rgba) {
    LCS_GFX_CALL(set_d3d12_video_frame(w, h, rgba), set_vulkan_video_frame(w, h, rgba));
}
inline void clear_video_frame() { LCS_GFX_CALL(clear_d3d12_video_frame(), clear_vulkan_video_frame()); }
inline void set_loading_bar(bool active, float progress) {
    LCS_GFX_CALL(set_d3d12_loading_bar(active, progress), set_vulkan_loading_bar(active, progress));
}
inline void present_loading_bar(float progress) {
    LCS_GFX_CALL(present_d3d12_loading_bar(progress), present_vulkan_loading_bar(progress));
}

inline void set_color_grading(float brightness, float contrast, float saturation) {
    LCS_GFX_CALL(set_d3d12_color_grading(brightness, contrast, saturation),
                 set_vulkan_color_grading(brightness, contrast, saturation));
}
inline void set_exposure(float light) { LCS_GFX_CALL(set_d3d12_exposure(light), set_vulkan_exposure(light)); }
inline void set_stochastic_mode(int mode) {
    LCS_GFX_CALL(set_d3d12_stochastic_mode(mode), set_vulkan_stochastic_mode(mode));
}
inline void set_anisotropy(int max) { LCS_GFX_CALL(set_d3d12_anisotropy(max), set_vulkan_anisotropy(max)); }
// Anti-aliasing and render scale of the 3D scene (display.msaa, display.scale).
// `upscaler`: display.upscaler (0, or 3 / 4 for FSR 3.1 / 4.1); `quality`, `sharpness`: its mode and 0..1.
inline void set_scene_quality(int msaa, int scale, int upscaler, int quality, float sharpness) {
    LCS_GFX_CALL(set_d3d12_scene_quality(msaa, scale, upscaler, quality, sharpness),
                 set_vulkan_scene_quality(msaa, scale, upscaler, quality, sharpness));
}
inline bool upscaler_available(int upscaler) {
    LCS_GFX_CALL(d3d12_upscaler_available(upscaler), vulkan_upscaler_available(upscaler));
}
// Where the game's picture is in the window; the rest is painted black.
inline void set_content_rect(int32_t x, int32_t y, int32_t w, int32_t h) {
    LCS_GFX_CALL(set_d3d12_content_rect(x, y, w, h), set_vulkan_content_rect(x, y, w, h));
}
inline void apply_ps2_post_process(const Ps2PostProcessParams& params) {
    LCS_GFX_CALL(apply_d3d12_ps2_post_process(params), apply_vulkan_ps2_post_process(params));
}
inline void set_rain_droplets(const float* packed_7f, size_t count) {
    LCS_GFX_CALL(set_d3d12_rain_droplets(packed_7f, count), set_vulkan_rain_droplets(packed_7f, count));
}

inline void set_viewport(float x, float y, float w, float h, float min_depth, float max_depth) {
    LCS_GFX_CALL(set_d3d12_viewport(x, y, w, h, min_depth, max_depth),
                 set_vulkan_viewport(x, y, w, h, min_depth, max_depth));
}
inline void set_scissor(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    LCS_GFX_CALL(set_d3d12_scissor(x, y, w, h), set_vulkan_scissor(x, y, w, h));
}
inline void clear_targets(bool clear_color, const float color[4], bool clear_depth, float depth,
                          bool clear_stencil, uint8_t stencil) {
    LCS_GFX_CALL(clear_d3d12_targets(clear_color, color, clear_depth, depth, clear_stencil, stencil),
                 clear_vulkan_targets(clear_color, color, clear_depth, depth, clear_stencil, stencil));
}
inline void bind_framebuffer(uint32_t fbo, uint32_t color_tex, uint32_t depth_tex, uint32_t w, uint32_t h) {
    LCS_GFX_CALL(bind_d3d12_framebuffer(fbo, color_tex, depth_tex, w, h),
                 bind_vulkan_framebuffer(fbo, color_tex, depth_tex, w, h));
}

inline bool register_program(uint32_t id, const TranslatedProgramHLSL& translated) {
    LCS_GFX_CALL(register_d3d12_program(id, translated), register_vulkan_program(id, translated));
}
inline void unregister_program(uint32_t id) {
    LCS_GFX_CALL(unregister_d3d12_program(id), unregister_vulkan_program(id));
}
inline void notify_buffer_deleted(uint32_t id) {
    LCS_GFX_CALL(notify_d3d12_buffer_deleted(id), notify_vulkan_buffer_deleted(id));
}

inline void upload_texture(uint32_t id, uint32_t w, uint32_t h, uint32_t format, uint32_t type,
                           const void* pixels, bool want_mips = false) {
    LCS_GFX_CALL(upload_d3d12_texture(id, w, h, format, type, pixels, want_mips),
                 upload_vulkan_texture(id, w, h, format, type, pixels, want_mips));
}
inline void upload_texture_rgba8(uint32_t id, uint32_t w, uint32_t h, std::vector<uint8_t>&& rgba,
                                 uint32_t mip_levels = 1) {
    LCS_GFX_CALL(upload_d3d12_texture_rgba8(id, w, h, std::move(rgba), mip_levels),
                 upload_vulkan_texture_rgba8(id, w, h, std::move(rgba), mip_levels));
}
inline void update_texture_sub(uint32_t id, int32_t x, int32_t y, uint32_t w, uint32_t h,
                               uint32_t format, uint32_t type, const void* pixels) {
    LCS_GFX_CALL(update_d3d12_texture_sub(id, x, y, w, h, format, type, pixels),
                 update_vulkan_texture_sub(id, x, y, w, h, format, type, pixels));
}
inline void upload_texture_async(uint32_t id, std::shared_ptr<TextureJob> job) {
    LCS_GFX_CALL(upload_d3d12_texture_async(id, std::move(job)), upload_vulkan_texture_async(id, std::move(job)));
}
inline void set_texture_param(uint32_t id, uint32_t pname, int32_t param) {
    LCS_GFX_CALL(set_d3d12_texture_param(id, pname, param), set_vulkan_texture_param(id, pname, param));
}
inline void set_texture_stochastic(uint32_t id, bool enabled) {
    LCS_GFX_CALL(set_d3d12_texture_stochastic(id, enabled), set_vulkan_texture_stochastic(id, enabled));
}
inline void delete_texture(uint32_t id) { LCS_GFX_CALL(delete_d3d12_texture(id), delete_vulkan_texture(id)); }

inline void draw(uint32_t program, const RenderState& state, uint32_t gl_mode, uint32_t first_vertex,
                 uint32_t count, bool indexed, uint32_t index_type, const void* index_ptr,
                 size_t index_available_bytes, const uint8_t* uniform_data, uint32_t uniform_size,
                 const uint32_t bound_textures[8], uint32_t active_attrib_mask, const VertexAttrDraw attribs[16]) {
    LCS_GFX_CALL(draw_d3d12(program, state, gl_mode, first_vertex, count, indexed, index_type, index_ptr,
                            index_available_bytes, uniform_data, uniform_size, bound_textures,
                            active_attrib_mask, attribs),
                 draw_vulkan(program, state, gl_mode, first_vertex, count, indexed, index_type, index_ptr,
                             index_available_bytes, uniform_data, uniform_size, bound_textures,
                             active_attrib_mask, attribs));
}
inline void draw_fast(uint32_t program, const RenderState& state, uint32_t gl_mode, uint32_t first_vertex,
                      uint32_t count, bool indexed, uint32_t index_type, const FastEboRef& ebo,
                      const uint8_t* uniform_data, uint32_t uniform_bytes, uint64_t uniform_version,
                      const uint32_t bound_textures[8], uint32_t active_attrib_mask,
                      const GLFastAttrRef attribs[16], const FastVaoLayout* vao_hint = nullptr,
                      uint32_t eff_uniform_bytes = 0) {
    LCS_GFX_CALL(draw_d3d12_fast(program, state, gl_mode, first_vertex, count, indexed, index_type, ebo,
                                 uniform_data, uniform_bytes, uniform_version, bound_textures,
                                 active_attrib_mask, attribs, vao_hint, eff_uniform_bytes),
                 draw_vulkan_fast(program, state, gl_mode, first_vertex, count, indexed, index_type, ebo,
                                  uniform_data, uniform_bytes, uniform_version, bound_textures,
                                  active_attrib_mask, attribs, vao_hint, eff_uniform_bytes));
}

// Saves the next finished frame as a BMP file.
inline void request_screenshot(const char* path) {
    LCS_GFX_CALL(set_d3d12_screenshot_request(path), set_vulkan_screenshot_request(path));
}
// Runs `hook` every frame right before the port's own menus and subtitles are drawn. Set it after the
// device exists: it belongs to the running backend.
inline void set_pre_overlay_hook(std::function<void()> hook) {
    LCS_GFX_CALL(set_d3d12_pre_overlay_hook(std::move(hook)), set_vulkan_pre_overlay_hook(std::move(hook)));
}
// Copies the frame drawn so far, scaled down to out_w x out_h RGBA; `done` gets it some frames later.
// One capture at a time: false while one is pending or when nothing can be copied now.
inline bool capture_thumbnail(uint32_t out_w, uint32_t out_h,
                              std::function<void(std::vector<uint8_t>&&, uint32_t, uint32_t)> done) {
    LCS_GFX_CALL(capture_d3d12_thumbnail(out_w, out_h, std::move(done)),
                 capture_vulkan_thumbnail(out_w, out_h, std::move(done)));
}

#else

inline bool is_initialized() { return false; }
inline void set_rain_droplets(const float*, size_t) {}
inline void request_screenshot(const char*) {}
inline void set_pre_overlay_hook(std::function<void()>) {}
inline bool capture_thumbnail(uint32_t, uint32_t, std::function<void(std::vector<uint8_t>&&, uint32_t, uint32_t)>) {
    return false;
}

#endif

#undef LCS_GFX_CALL

} // namespace lcs::graphics::gfx
