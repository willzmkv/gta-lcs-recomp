#pragma once

#if defined(LCS_ENABLE_VULKAN)

#include "vulkan_backend.h"

#include <vulkan/vulkan.h>
#include <SDL3/SDL.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace lcs::graphics::vulkan {

constexpr uint32_t kFramesInFlight = 2;
constexpr size_t kUploadRingBytesPerFrame = 128ULL * 1024ULL * 1024ULL; // 128 MB per frame
constexpr uint32_t kMaxSamplers = 8;
constexpr uint32_t kDenseIdLimit = 1u << 20; // 1M cap to avoid runaway memory on bogus guest IDs

struct VulkanUploadSlice {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint8_t* cpu_ptr = nullptr;
    size_t size = 0;
};

struct CachedGpuBuffer {
    uint32_t id = 0;
    uint64_t version = 0;
    size_t size = 0;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t* mapped = nullptr;
};

struct VulkanTexture {
    uint32_t id = 0;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mip_levels = 1;
    uint32_t wrap_s = 0x2901;     // GL_REPEAT
    uint32_t wrap_t = 0x2901;     // GL_REPEAT
    uint32_t min_filter = 0x2601; // GL_LINEAR
    uint32_t mag_filter = 0x2601; // GL_LINEAR
    bool is_depth = false;
    bool stochastic = false;
    VkSampler cached_sampler = VK_NULL_HANDLE;
    int cached_aniso = -1;
    std::shared_ptr<lcs::graphics::TextureJob> pending_job;
};

struct VulkanProgram {
    uint32_t id = 0;
    VkShaderModule vs_module = VK_NULL_HANDLE;
    VkShaderModule ps_module = VK_NULL_HANDLE;
    std::vector<AttribLayout> attribs;
    uint32_t cbuffer_size = 256;
    uint32_t attrib_mask = 0;
    bool valid = false;
    // Saved for on-demand (sint_mask, uint_mask) VS variant compilation (mandatory Vulkan SINT/UINT vertex formats)
    std::string vs_preprocessed;
    std::string fs_preprocessed;
    std::unordered_map<std::string, int32_t> bound_attribs;
    std::unordered_map<uint64_t, VkShaderModule> vs_variants;
};

struct NativeVertexInputDesc {
    uint32_t binding_count = 0;
    uint32_t attr_count = 0;
    VkVertexInputBindingDescription bindings[16]{};
    VkVertexInputAttributeDescription attrs[16]{};
    uint64_t layout_hash = 0;
};

struct PipelineKey {
    uint32_t prog_id = 0;
    uint32_t topology = 0;
    uint32_t color_format = 0;
    uint32_t depth_format = 0;
    uint32_t sint_mask = 0;
    uint32_t uint_mask = 0;
    uint64_t vertex_layout_hash = 0;
    uint64_t state_hash = 0;

    bool operator==(const PipelineKey& o) const {
        return prog_id == o.prog_id &&
               topology == o.topology &&
               color_format == o.color_format &&
               depth_format == o.depth_format &&
               sint_mask == o.sint_mask &&
               uint_mask == o.uint_mask &&
               vertex_layout_hash == o.vertex_layout_hash &&
               state_hash == o.state_hash;
    }
};

struct PipelineKeyHash {
    size_t operator()(const PipelineKey& k) const noexcept {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ULL; };
        mix(k.prog_id);
        mix(k.topology);
        mix(k.color_format);
        mix(k.depth_format);
        mix((static_cast<uint64_t>(k.sint_mask) << 32) | k.uint_mask);
        mix(k.vertex_layout_hash);
        mix(k.state_hash);
        return static_cast<size_t>(h);
    }
};

struct SamplerKey {
    uint32_t wrap_s = 0x2901;
    uint32_t wrap_t = 0x2901;
    uint32_t min_filter = 0x2601;
    uint32_t mag_filter = 0x2601;
    uint32_t max_aniso = 1;

    bool operator==(const SamplerKey& o) const {
        return wrap_s == o.wrap_s && wrap_t == o.wrap_t &&
               min_filter == o.min_filter && mag_filter == o.mag_filter &&
               max_aniso == o.max_aniso;
    }
};

struct SamplerKeyHash {
    size_t operator()(const SamplerKey& k) const noexcept {
        uint64_t h = k.wrap_s;
        h = h * 31 + k.wrap_t;
        h = h * 31 + k.min_filter;
        h = h * 31 + k.mag_filter;
        h = h * 31 + k.max_aniso;
        return static_cast<size_t>(h);
    }
};

struct DescSetCacheKey {
    VkImageView views[kMaxSamplers]{};
    VkSampler samplers[kMaxSamplers]{};
    uint32_t ubo0_range = 256;
    uint8_t sto_mask = 0;

    bool operator==(const DescSetCacheKey& o) const {
        if (ubo0_range != o.ubo0_range || sto_mask != o.sto_mask) return false;
        for (uint32_t i = 0; i < kMaxSamplers; ++i) {
            if (views[i] != o.views[i] || samplers[i] != o.samplers[i]) return false;
        }
        return true;
    }
};

struct DescSetCacheKeyHash {
    size_t operator()(const DescSetCacheKey& k) const noexcept {
        uint64_t h = 14695981039346656037ULL ^ k.ubo0_range ^ (static_cast<uint64_t>(k.sto_mask) << 24);
        for (uint32_t i = 0; i < kMaxSamplers; ++i) {
            h ^= reinterpret_cast<uintptr_t>(k.views[i]);
            h *= 1099511628211ULL;
            h ^= reinterpret_cast<uintptr_t>(k.samplers[i]);
            h *= 1099511628211ULL;
        }
        return static_cast<size_t>(h);
    }
};

struct DeferredDestroy {
    uint64_t retire_frame = 0;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
};

struct DynBufSlice {
    uint64_t version = 0;
    VkDeviceSize base_offset = 0;
    size_t size = 0;
};

struct FrameContext {
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkSemaphore image_available = VK_NULL_HANDLE;
    VkSemaphore render_finished = VK_NULL_HANDLE;
    VkFence in_flight = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;

    VkBuffer upload_buffer = VK_NULL_HANDLE;
    VkDeviceMemory upload_memory = VK_NULL_HANDLE;
    uint8_t* upload_mapped = nullptr;
    size_t upload_offset = 0;
    size_t upload_capacity = 0;
    VkDeviceSize color_grade_ubo_offsets[8]{};

    std::unordered_map<DescSetCacheKey, VkDescriptorSet, DescSetCacheKeyHash> desc_cache;
    std::unordered_map<uint32_t, DynBufSlice> dyn_buf_cache;
    bool last_desc_valid = false;
    DescSetCacheKey last_desc_key{};
    VkDescriptorSet last_desc_set = VK_NULL_HANDLE;

    uint64_t frame_number = 0;
    uint32_t draws_this_frame = 0;
    uint32_t prog_draws[64]{};
    uint32_t prog_slow_draws[64]{};
};

struct VulkanState {
    bool initialized = false;
    bool offscreen_only = false;
    SDL_Window* sdl_window = nullptr;

    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties device_props{};
    VkPhysicalDeviceMemoryProperties mem_props{};
    VkDevice device = VK_NULL_HANDLE;
    uint32_t graphics_queue_family = 0;
    VkQueue graphics_queue = VK_NULL_HANDLE;

    // Swapchain (when !offscreen_only)
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D swapchain_extent{1280, 720};
    uint32_t current_sync_interval = 1;
    std::vector<VkImage> swapchain_images;
    std::vector<VkImageView> swapchain_views;
    std::vector<VkImageLayout> swapchain_layouts;
    uint32_t current_image_index = 0;

    // Offscreen color target (used when hidden/headless or swapchain unavailable)
    VkImage offscreen_color = VK_NULL_HANDLE;
    VkDeviceMemory offscreen_color_mem = VK_NULL_HANDLE;
    VkImageView offscreen_color_view = VK_NULL_HANDLE;
    VkImageLayout offscreen_color_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    // Main depth-stencil target
    VkFormat depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
    VkImage depth_image = VK_NULL_HANDLE;
    VkDeviceMemory depth_memory = VK_NULL_HANDLE;
    VkImageView depth_view = VK_NULL_HANDLE;
    VkImageLayout depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    // Shared PS2 post-process, pause menu blur, and rain droplet resources
    VulkanTexture pp_scene_copy{};
    VulkanTexture pp_quarter{};
    VulkanTexture pp_history{};
    uint32_t pp_width = 0;
    uint32_t pp_height = 0;
    VkFormat pp_format = VK_FORMAT_UNDEFINED;
    bool pp_history_valid = false;

    VkSampler pp_linear_clamp_sampler = VK_NULL_HANDLE;
    VkPipeline pp_ps2_radiosity_pipe = VK_NULL_HANDLE;
    VkPipeline pp_ps2_composite_pipe = VK_NULL_HANDLE;
    VkPipeline pp_menu_blur_down_pipe = VK_NULL_HANDLE;
    VkPipeline pp_menu_blur_up_pipe = VK_NULL_HANDLE;
    VkPipeline pp_rain_droplet_pipe = VK_NULL_HANDLE;
    VkPipeline pp_video_pipe = VK_NULL_HANDLE;
    VkFormat pp_pipe_format = VK_FORMAT_UNDEFINED;

    static constexpr uint32_t kVideoOverlayTexId = 0x7FFFFF01u;
    bool video_overlay_active = false;
    uint32_t video_width = 0;
    uint32_t video_height = 0;
    bool loading_bar_active = false;
    float loading_bar_progress = 0.0f;

    std::mutex rain_droplets_mtx;
    std::vector<float> rain_droplets_7f;
    bool rain_droplets_drawn_this_frame = false;

    // Shared pipeline & descriptor layouts
    VkDescriptorSetLayout desc_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;

    // Frames in flight
    std::array<FrameContext, kFramesInFlight> frames{};
    uint32_t frame_idx = 0;
    uint64_t total_frames = 0;
    bool frame_active = false;
    bool rendering_active = false;
    bool swapchain_needs_recreate = false;

    // Per-frame redundant bind avoidance
    VkPipeline bound_pipeline = VK_NULL_HANDLE;
    bool last_pipe_valid = false;
    PipelineKey last_pipe_key{};
    VkPipeline last_pipe = VK_NULL_HANDLE;
    uint64_t cached_state_seq = UINT64_MAX;
    uint64_t cached_state_hash = 0;
    VkBuffer bound_ebo = VK_NULL_HANDLE;
    VkDeviceSize bound_ebo_offset = 0;
    VkIndexType bound_ebo_type = VK_INDEX_TYPE_UINT16;
    uint32_t bound_vb_count = 0;
    VkBuffer bound_vbs[16]{};
    VkDeviceSize bound_vb_offs[16]{};
    bool viewport_dirty = true;
    bool scissor_dirty = true;
    uint32_t bound_stencil_ref = UINT32_MAX;
    bool bound_depth_bias_valid = false;
    float bound_depth_bias_const = 0.0f;
    float bound_depth_bias_slope = 0.0f;

    // Active render target (FBO 0 = main swapchain/offscreen)
    uint32_t bound_fbo = 0;
    uint32_t bound_fbo_color_tex = 0;
    uint32_t bound_fbo_depth_tex = 0;
    uint32_t active_rt_width = 1280;
    uint32_t active_rt_height = 720;

    // Dynamic viewport / scissor
    VkViewport viewport{0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, {1280, 720}};
    bool scissor_set = false;

    // Color grading & global params
    float color_grade[4] = {1.0f, 1.0f, 1.0f, 0.0f};
    int stochastic_mode = 0;
    int max_anisotropy = 16;

    // Fallback 1x1 white texture
    VulkanTexture white_tex{};

    // Resource maps + fast dense pointer tables (capped at kDenseIdLimit)
    std::unordered_map<uint32_t, VulkanProgram> programs;
    std::vector<VulkanProgram*> prog_ptrs;
    std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash> pipelines;
    std::unordered_map<uint32_t, std::unique_ptr<VulkanTexture>> textures;
    std::vector<VulkanTexture*> tex_ptrs;
    std::unordered_map<uint32_t, std::unique_ptr<CachedGpuBuffer>> gpu_buffers;
    std::vector<CachedGpuBuffer*> buf_ptrs;
    std::unordered_map<SamplerKey, VkSampler, SamplerKeyHash> samplers;
    std::deque<DeferredDestroy> deferred_destroys;

    // Screenshot / hooks
    std::string screenshot_path;
    std::function<void()> pre_overlay_hook;

    // Stats
    uint64_t total_draws = 0;
    uint32_t tex_uploads_this_frame = 0;
};

extern VulkanState g_vk;

// Resource helpers (vulkan_resources.cpp)
uint32_t find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags properties);
bool create_upload_ring(FrameContext& frame, size_t capacity);
void destroy_upload_ring(FrameContext& frame);
VulkanUploadSlice alloc_upload_slice(FrameContext& frame, size_t size, size_t alignment);
void transition_image_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
                             VkImageLayout old_layout, VkImageLayout new_layout,
                             uint32_t mip_levels = 1);
bool create_depth_target(uint32_t width, uint32_t height);
void destroy_depth_target();
bool create_offscreen_color_target(uint32_t width, uint32_t height);
void destroy_offscreen_color_target();
bool create_white_fallback_texture();
void destroy_white_fallback_texture();
VkSampler get_or_create_sampler(VulkanTexture& tex);
VulkanTexture* get_or_ready_texture(uint32_t tex_id);
CachedGpuBuffer* get_or_upload_cached_buffer(uint32_t buf_id, uint64_t version,
                                             const uint8_t* data, size_t size);
void flush_deferred_destroys(uint64_t completed_frame);
void destroy_all_resources();

// Pipeline helpers (vulkan_pipeline.cpp)
bool create_shared_pipeline_layout();
void destroy_shared_pipeline_layout();
VkPipeline get_or_create_pipeline(VulkanProgram& prog,
                                  const VulkanRenderState& state,
                                  VkPrimitiveTopology topology,
                                  VkFormat color_fmt,
                                  VkFormat depth_fmt,
                                  const NativeVertexInputDesc& vi_desc,
                                  uint32_t sint_mask = 0,
                                  uint32_t uint_mask = 0,
                                  uint64_t state_seq_hint = UINT64_MAX);
VkPipeline create_postprocess_pipeline(const char* vs_hlsl,
                                       const char* ps_hlsl,
                                       const char* label,
                                       VkFormat color_format,
                                       VkPrimitiveTopology topology,
                                       bool alpha_blend,
                                       const VkVertexInputBindingDescription* vi_bindings = nullptr,
                                       uint32_t vi_binding_count = 0,
                                       const VkVertexInputAttributeDescription* vi_attrs = nullptr,
                                       uint32_t vi_attr_count = 0);
void destroy_all_pipelines();

// Rendering pass helpers (vulkan_backend.cpp)
void ensure_rendering_begun();
void end_rendering_if_active();

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
