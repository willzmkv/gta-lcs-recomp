#pragma once

#if defined(LCS_ENABLE_VULKAN)

#include "vulkan_backend.h"
#include "graphics/fsr/scene_motion.h"
#include "graphics/scene_target.h"

// volk loads every Vulkan entry point at run time: nothing links against the Vulkan loader, so the game
// still starts (with Direct3D 12) on a machine without one. The macros come from CMakeLists.txt.
#include <volk.h>
#include <vk_mem_alloc.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace lcs::graphics::vulkan {

constexpr uint32_t kFramesInFlight = 2;
constexpr size_t kUploadChunkBytes = 32ULL * 1024ULL * 1024ULL; // a frame's uploads grow by whole chunks
constexpr uint32_t kMaxSamplers = 8;
// Descriptor bindings: 0 = b0 (dynamic), 1 = b1, then t0.. and s0..
constexpr uint32_t kTextureBindingBase = 2;
constexpr uint32_t kSamplerBindingBase = kTextureBindingBase + kMaxSamplers;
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
    VmaAllocation alloc = VK_NULL_HANDLE;
};

// Never a frame number: the texture was not used yet.
constexpr uint64_t kNeverUsed = UINT64_MAX;

struct VulkanTexture {
    uint32_t id = 0;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t view_serial = 0; // see DescSetKey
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
    float cached_mip_bias = 0.0f;
    // The frame that last sampled or rendered to the image. Uploads run before the frame's draws, so an
    // image already used by this frame is replaced instead of being written under those draws.
    uint64_t last_used_frame = kNeverUsed;
    std::shared_ptr<lcs::graphics::TextureJob> pending_job;
    // Pixels uploaded while no frame is open; begin_vulkan_frame() records them.
    std::vector<uint8_t> pending_rgba;
    uint32_t pending_width = 0;
    uint32_t pending_height = 0;
    uint32_t pending_mips = 0;
};

struct VulkanProgram {
    uint32_t id = 0;
    VkShaderModule vs_module = VK_NULL_HANDLE;
    VkShaderModule ps_module = VK_NULL_HANDLE;
    std::vector<AttribLayout> attribs;
    uint32_t cbuffer_size = 256;
    uint32_t attrib_mask = 0;
    bool valid = false;
    fsr::ProgramInfo matrices;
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
    uint32_t samples = 1;
    uint32_t sint_mask = 0;
    uint32_t uint_mask = 0;
    uint64_t vertex_layout_hash = 0;
    uint64_t state_hash = 0;

    bool operator==(const PipelineKey& o) const {
        return prog_id == o.prog_id &&
               topology == o.topology &&
               color_format == o.color_format &&
               depth_format == o.depth_format &&
               samples == o.samples &&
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
        mix(k.samples);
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
    float mip_bias = 0.0f;

    bool operator==(const SamplerKey& o) const {
        return wrap_s == o.wrap_s && wrap_t == o.wrap_t &&
               min_filter == o.min_filter && mag_filter == o.mag_filter &&
               max_aniso == o.max_aniso && mip_bias == o.mip_bias;
    }
};

struct SamplerKeyHash {
    size_t operator()(const SamplerKey& k) const noexcept {
        uint64_t h = k.wrap_s;
        h = h * 31 + k.wrap_t;
        h = h * 31 + k.min_filter;
        h = h * 31 + k.mag_filter;
        h = h * 31 + k.max_aniso;
        h = h * 31 + std::hash<float>{}(k.mip_bias);
        return static_cast<size_t>(h);
    }
};

// What a descriptor set points to. Textures are named by a serial that is never reused, since the driver
// does reuse the handles of destroyed views.
struct DescSetKey {
    uint32_t views[kMaxSamplers]{};
    VkSampler samplers[kMaxSamplers]{};
    VkBuffer ubo0_buffer = VK_NULL_HANDLE; // the upload chunk with the draw's uniforms (freeing one resets the sets)
    uint32_t ubo0_range = 0;
    uint32_t sto_mask = 0;
};
static_assert(sizeof(DescSetKey) == 112, "compared with memcmp: no padding");

// The descriptor sets of one frame in flight, kept from frame to frame: most draws use the textures they used
// a frame ago. Open addressing, at most half full; emptied (with the pools) when it fills up.
class DescSetCache {
public:
    static constexpr size_t kCapacity = 16384;
    static constexpr size_t kMaxEntries = kCapacity / 2;

    static uint64_t hash(const DescSetKey& key);
    VkDescriptorSet find(const DescSetKey& key, uint64_t h) const;
    void insert(const DescSetKey& key, uint64_t h, VkDescriptorSet set);
    bool full() const { return m_keys.size() >= kMaxEntries; }
    void clear();

private:
    struct Slot {
        uint64_t hash = 0;
        VkDescriptorSet set = VK_NULL_HANDLE; // null: free slot
        uint32_t key = 0;
    };
    std::vector<Slot> m_slots;
    std::vector<DescSetKey> m_keys;
};

// Objects the GPU may still be using: destroyed once the frames that could reference them are done.
struct DeferredDestroy {
    uint64_t retire_frame = 0;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkShaderModule shader = VK_NULL_HANDLE;
};

struct DynBufSlice {
    uint64_t version = 0;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize base_offset = 0;
    size_t size = 0;
};

struct UploadChunk {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    uint8_t* mapped = nullptr;
    size_t capacity = 0;
    size_t offset = 0;
};

// A frame copied to host memory (screenshots, save pictures), handed over when the GPU is done with it.
struct ReadbackJob {
    uint64_t frame = 0;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    const uint8_t* mapped = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    bool bgra = false;
    std::function<void(const ReadbackJob&)> done;
};

struct FrameContext {
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBuffer upload_cmd = VK_NULL_HANDLE; // submitted before `cmd`
    bool upload_cmd_open = false;
    VkSemaphore image_available = VK_NULL_HANDLE;
    VkFence in_flight = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> desc_pools;
    size_t desc_pool_idx = 0;

    std::vector<UploadChunk> chunks;
    size_t chunk_idx = 0;
    uint32_t idle_chunk_frames = 0;
    VkBuffer color_grade_ubo_buffer = VK_NULL_HANDLE;
    VkDeviceSize color_grade_ubo_offsets[8]{}; // always the same: the first slice of the first chunk

    DescSetCache desc_cache;
    std::unordered_map<uint32_t, DynBufSlice> dyn_buf_cache;
    bool last_desc_valid = false;
    DescSetKey last_desc_key{};
    VkDescriptorSet last_desc_set = VK_NULL_HANDLE;
};

// What the open pass renders to
struct ActiveTargets {
    VkFormat color_format = VK_FORMAT_UNDEFINED; // undefined: a depth-only pass (the shadow map)
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{1, 1};
    uint32_t samples = 1;
    float scale_x = 1.0f, scale_y = 1.0f; // of the scene: multiply the viewport and the scissor
    fsr::Jitter jitter{};                 // added to the viewport, pixels
};

// The value of a vertex attribute the game left disabled, as uploaded in this frame.
struct ConstantAttrib {
    uint64_t frame = kNeverUsed;
    float value[4]{};
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
};

struct VulkanState {
    bool initialized = false;
    bool device_lost = false;
    bool offscreen_only = false;     // no surface: render and never present (hidden runs on Linux, tests)
    void* native_window = nullptr;   // HWND on Windows, SDL_Window* on Linux
    std::thread::id render_thread{};

    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties device_props{};
    bool has_anisotropy = false;
    bool has_depth_bias_clamp = false;
    bool has_memory_budget = false;
    VkDevice device = VK_NULL_HANDLE;
    VmaAllocator allocator = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debug_messenger = VK_NULL_HANDLE;
    uint32_t graphics_queue_family = 0;
    VkQueue graphics_queue = VK_NULL_HANDLE;

    // What the game renders to at frame buffer 0: the swapchain image itself, or main_color when the
    // window's size differs from the size the game asked for (scaled when presented) or nothing is presented.
    VkExtent2D main_extent{1280, 720};
    VkExtent2D requested_extent{1280, 720}; // becomes main_extent when the next frame begins
    bool use_main_color = false;
    bool main_cleared = false; // the first pass of a frame clears the target
    VulkanTexture main_color{};

    // Swapchain (when !offscreen_only)
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D swapchain_extent{1280, 720};
    uint32_t current_sync_interval = 1;
    std::vector<VkImage> swapchain_images;
    std::vector<VkImageView> swapchain_views;
    std::vector<VkImageLayout> swapchain_layouts;
    std::vector<VkSemaphore> render_finished; // one per swapchain image
    uint32_t current_image_index = 0;
    bool swapchain_direct = false; // the game can draw straight into the swapchain's images
    bool image_acquired = false;   // this frame has an image to present

    // Main depth-stencil target
    VkFormat depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
    VulkanTexture main_depth{};

    // The 3D scene's own target (anti-aliasing, render scale), reduced into the main one by resolve_vulkan_scene()
    // before the HUD. None when both options are off.
    gfx::SceneQuality scene_requested{};
    gfx::SceneQuality scene_fallback{};  // without the upscaler, when it is not available
    float upscaler_sharpness = 0.8f;
    gfx::SceneQuality scene{};           // what the graphics card could hold
    gfx::SceneQuality scene_built_for{}; // the request and the picture the targets were made for
    VkExtent2D scene_built_extent{};
    VkFormat scene_built_format = VK_FORMAT_UNDEFINED;
    VulkanTexture scene_color{};
    VulkanTexture scene_depth{};
    VulkanTexture scene_resolved{};      // one sample per pixel, still at the render scale
    VkPipeline pp_scene_downscale_pipe = VK_NULL_HANDLE;
    VkPipeline pp_exposure_pipe = VK_NULL_HANDLE;
    bool scene_open = false;             // this frame still draws to it
    bool scene_cleared = false;
    bool scene_expected = false;         // with an upscaler: the last frame had a 3D camera (menus are drawn at the window's size)
    bool main_depth_stale = false;       // the scene's depth stayed in its own target
    gfx::PixelRect content{};            // where the game's picture is in the window (empty: everywhere)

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
    bool pipeline_cache_dirty = false;
    uint64_t last_pipeline_frame = 0; // when a pipeline was last created

    // Frames in flight
    std::array<FrameContext, kFramesInFlight> frames{};
    uint32_t frame_idx = 0;
    uint64_t total_frames = 0;
    bool frame_active = false;
    bool rendering_active = false;
    bool targets_dirty = false; // the size, the vsync mode or the surface changed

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
    VkRect2D bound_scissor{};
    uint32_t bound_stencil_ref = UINT32_MAX;
    bool bound_depth_bias_valid = false;
    float bound_depth_bias_const = 0.0f;
    float bound_depth_bias_clamp = 0.0f;
    float bound_depth_bias_slope = 0.0f;

    ConstantAttrib constant_attribs[16]{};

    // Active render target (FBO 0 = main swapchain/offscreen)
    ActiveTargets active{};
    uint32_t bound_fbo = 0;
    uint32_t bound_fbo_color_tex = 0;
    uint32_t bound_fbo_depth_tex = 0;

    // Dynamic viewport / scissor
    VkViewport viewport{0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, {1280, 720}};
    bool scissor_set = false;

    // Color grading & global params
    float color_grade[4] = {1.0f, 1.0f, 1.0f, 0.0f};
    float exposure = 1.0f;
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
    std::vector<uint32_t> pending_textures; // ids with pending_rgba
    std::vector<ReadbackJob> readbacks;
    bool thumbnail_pending = false;
    std::vector<uint32_t> scratch_indices;
    std::vector<uint32_t> scratch_expanded;

    // Screenshot / hooks
    std::string screenshot_path;
    std::function<void()> pre_overlay_hook;

    // Stats
    uint64_t total_draws = 0;
    std::atomic<uint32_t> validation_errors{0};
    std::atomic<uint32_t> validation_warnings{0};
};

extern VulkanState g_vk;

// Logs a failed call; a lost device also stops all rendering and closes the window. True on success.
bool vk_check(VkResult result, const char* what);

// Memory and resources (vulkan_resources.cpp)
bool create_allocator();
void destroy_allocator();
VulkanUploadSlice alloc_upload_slice(FrameContext& frame, size_t size, size_t alignment);
void begin_frame_uploads(FrameContext& frame); // rewinds the chunks, records the uploads made between frames
void destroy_upload_chunks(FrameContext& frame);
VkCommandBuffer frame_upload_cmd();            // opened on first use in a frame
void transition_image_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
                             VkImageLayout old_layout, VkImageLayout new_layout,
                             uint32_t mip_levels = 1);
void transition_texture(VkCommandBuffer cmd, VulkanTexture& tex, VkImageLayout new_layout);
bool create_texture_image(VulkanTexture& tex, uint32_t width, uint32_t height, uint32_t mip_levels,
                          VkFormat format, VkImageUsageFlags usage, uint32_t samples = 1);
void retire_texture_image(VulkanTexture& tex); // destroyed once the GPU is done with it
void defer_destroy(const DeferredDestroy& objects);
bool create_main_depth(uint32_t width, uint32_t height);
bool create_white_fallback_texture();
VkSampler get_or_create_sampler(VulkanTexture& tex);
VulkanTexture* get_or_ready_texture(uint32_t tex_id);
CachedGpuBuffer* get_or_upload_cached_buffer(uint32_t buf_id, uint64_t version,
                                             const uint8_t* data, size_t size);
void flush_deferred_destroys(uint64_t completed_frame);
bool record_readback(VkImage image, VkImageLayout& layout, VkFormat format, uint32_t width, uint32_t height,
                     std::function<void(const ReadbackJob&)> done);
void service_readbacks(bool all);
void destroy_all_resources();

// Shaders (vulkan_shaders.cpp)
bool compile_hlsl_to_spirv(const std::string& source, VkShaderStageFlagBits stage, const std::string& label,
                           std::vector<uint32_t>& out_spirv);
void create_pipeline_cache();
void save_pipeline_cache(); // to disk, when there is anything new
void save_and_destroy_pipeline_cache();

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
                                  uint64_t state_seq_hint = UINT64_MAX,
                                  uint32_t samples = 1);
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

// The frame's main colour target
struct MainTarget {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout* layout = nullptr;
};
MainTarget main_target();

// Rendering pass helpers (vulkan_backend.cpp)
void upload_color_grading(FrameContext& f);
void reset_descriptor_sets(FrameContext& f); // forgets every set of a frame the GPU is done with
bool ensure_frame_open(); // Direct3D 12 opens a frame on the first draw outside one: so does this backend
void ensure_rendering_begun(); // g_vk.active describes the pass; it stays closed when the target is not ready
void end_rendering_if_active();
void paint_content_bars(); // black, around a picture smaller than the window

// Draws (vulkan_draw.cpp)
size_t uniform_alignment();
VkDescriptorSet get_or_alloc_desc_set(FrameContext& f, VulkanTexture* const textures[kMaxSamplers],
                                      const VkSampler samplers[kMaxSamplers],
                                      VkBuffer ubo0_buffer, uint32_t ubo0_range, uint8_t sto_mask);

// Full-screen passes (vulkan_postprocess.cpp)
struct PassTarget {
    VkImageView view = VK_NULL_HANDLE;
    VkExtent2D extent{};
};
extern const char* const kFullscreenVS;
void draw_pass(const PassTarget& target, VkPipeline pipeline, const void* constants, size_t constant_bytes,
               VulkanTexture* t0, VulkanTexture* t1, VulkanTexture* t2, bool keep_target,
               const VulkanUploadSlice* vertices = nullptr, uint32_t vertex_count = 4);
void begin_main_pass_target(const MainTarget& main);
bool create_postprocess_sampler();
void retire_postprocess_targets();
void ensure_scene_targets(); // between frames
void retire_scene_targets();
void draw_frame_overlays(); // the video, the rain, the menu's blur, the port's menus and subtitles

// FSR 3.1 / 4.1 (vulkan_fsr.cpp)
struct MoverDraw { // the mesh of a draw, to be drawn again for its motion
    int32_t index = fsr::SceneMotion::kNotAMover;
    bool skinned = false;
    VkPrimitiveTopology topology{};
    VkVertexInputBindingDescription bindings[3]{}; // position, bones, weights
    VkFormat formats[3]{};
    VkBuffer buffers[3]{};
    VkDeviceSize offsets[3]{};
    VkBuffer index_buffer = VK_NULL_HANDLE;
    VkDeviceSize index_offset = 0;
    VkIndexType index_type = VK_INDEX_TYPE_UINT16;
    uint32_t count = 0, first_vertex = 0;
};
void set_upscaler_backend();                                // the device was created
bool create_upscaler_targets(const gfx::SceneQuality& q);   // the scene's colour and depth, and the upscaler's own
void retire_upscaler_targets();
void destroy_upscaler();                                    // the GPU is idle
void begin_upscaler_scene();
fsr::SceneMotion& scene_motion();
void keep_scene_depth();                                    // the depth so far is the scene's: a clear follows
void add_mover_draw(const MoverDraw& draw);
void upscale_scene(const MainTarget& main);                 // the scene, at the window's size, into the main target
bool create_depth_sample_view(const VulkanTexture& depth, VulkanTexture& out); // `out` has a view and no image

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
