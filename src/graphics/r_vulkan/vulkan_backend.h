#pragma once

#include "graphics/gfx_types.h"
#include "graphics/render_bridge.h"
#include "graphics/shader_compiler.h"
#include "graphics/texture_pipeline.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace lcs::graphics::vulkan {

using VulkanRenderState = gfx::RenderState;
using VulkanVertexAttrDraw = gfx::VertexAttrDraw;
using VulkanFastAttrRef = GLFastAttrRef;
using VulkanFastVaoLayout = gfx::FastVaoLayout;
using VulkanFastEboRef = gfx::FastEboRef;

bool init_vulkan_device(void* native_window, uint32_t width, uint32_t height);
void resize_vulkan_swapchain(uint32_t width, uint32_t height);
void wait_vulkan_frame_latency();
void begin_vulkan_frame();
void clear_vulkan_targets(bool clear_color, const float color[4],
                          bool clear_depth, float depth,
                          bool clear_stencil, uint8_t stencil);
void set_vulkan_viewport(float x, float y, float width, float height, float min_depth, float max_depth);
void set_vulkan_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height);
void bind_vulkan_framebuffer(uint32_t fbo_id, uint32_t color_tex_id, uint32_t depth_tex_id,
                             uint32_t width, uint32_t height);
void set_vulkan_exposure(float light);
void set_vulkan_color_grading(float brightness_mul, float contrast_mul, float saturation_mul);
void set_vulkan_texture_stochastic(uint32_t tex_id, bool enabled);
void set_vulkan_stochastic_mode(int mode);
void set_vulkan_anisotropy(int max_anisotropy);
// From the next frame on. `upscaler`: 0, or 3 / 4 for FSR 3.1 / 4.1, which take the place of the other two.
void set_vulkan_scene_quality(int msaa, int scale, int upscaler, int quality, float sharpness);
bool vulkan_upscaler_available(int upscaler); // render thread; the first question loads AMD's library
void set_vulkan_content_rect(int32_t x, int32_t y, int32_t width, int32_t height);
// Ends the 3D scene: what follows (the HUD) is drawn at the window's resolution, one sample per pixel.
void resolve_vulkan_scene();
void apply_vulkan_ps2_post_process(const Ps2PostProcessParams& params);
void set_vulkan_rain_droplets(const float* packed_7f, size_t count);

bool register_vulkan_program(uint32_t prog_id, const TranslatedProgramHLSL& translated);
void unregister_vulkan_program(uint32_t prog_id);

void upload_vulkan_texture(uint32_t tex_id, uint32_t width, uint32_t height,
                           uint32_t format, uint32_t type, const void* pixels, bool want_mips = false);
void upload_vulkan_texture_rgba8(uint32_t tex_id, uint32_t width, uint32_t height,
                                 std::vector<uint8_t>&& rgba_pixels, uint32_t mip_levels = 1);
void update_vulkan_texture_sub(uint32_t tex_id, int32_t xoffset, int32_t yoffset,
                               uint32_t width, uint32_t height,
                               uint32_t format, uint32_t type, const void* pixels);
void set_vulkan_texture_param(uint32_t tex_id, uint32_t pname, int32_t param);
void delete_vulkan_texture(uint32_t tex_id);
void upload_vulkan_texture_async(uint32_t tex_id, std::shared_ptr<lcs::graphics::TextureJob> job);

void draw_vulkan(uint32_t prog_id,
                 const VulkanRenderState& state,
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
                 const VulkanVertexAttrDraw attribs[16]);

void draw_vulkan_fast(uint32_t prog_id,
                      const VulkanRenderState& state,
                      uint32_t gl_mode,
                      uint32_t first_vertex,
                      uint32_t count,
                      bool indexed,
                      uint32_t index_type,
                      const VulkanFastEboRef& ebo,
                      const uint8_t* uniform_data,
                      uint32_t uniform_bytes,
                      uint64_t uniform_version,
                      const uint32_t bound_tex_ids[8],
                      uint32_t active_attr_mask,
                      const VulkanFastAttrRef attrs[16],
                      const VulkanFastVaoLayout* vao_hint = nullptr,
                      uint32_t eff_uniform_bytes = 0);

void notify_vulkan_buffer_deleted(uint32_t buf_id);
void end_vulkan_frame_and_present(uint32_t sync_interval = 1);
void set_vulkan_loading_bar(bool active, float progress);
void present_vulkan_loading_bar(float progress);
void set_vulkan_video_frame(uint32_t width, uint32_t height, const void* rgba_pixels);
void clear_vulkan_video_frame();
void shutdown_vulkan();
bool is_vulkan_initialized();
bool is_vulkan_device_lost(); // the GPU stopped answering: the game is closing
void set_vulkan_screenshot_request(const char* filepath);
void set_vulkan_pre_overlay_hook(std::function<void()> hook);
bool capture_vulkan_thumbnail(uint32_t out_w, uint32_t out_h,
                              std::function<void(std::vector<uint8_t>&&, uint32_t, uint32_t)> done);

// Textures of the port's own menus. Created inside an open frame (the overlay is drawn in one); the
// memory goes back once the GPU no longer uses it. The handle is opaque.
void* create_vulkan_overlay_texture(const uint8_t* rgba, uint32_t width, uint32_t height);
void* vulkan_overlay_texture_view(void* texture); // VkImageView
void* vulkan_overlay_sampler();                   // VkSampler
void destroy_vulkan_overlay_texture(void* texture);

} // namespace lcs::graphics::vulkan
