#if defined(LCS_ENABLE_VULKAN)

// FSR 3.1 / 4.1: the 3D scene is drawn smaller than the window and rebuilt at its size from this frame and the ones before.
// fsr/scene_motion.h works out how everything moved; here are the pictures, the passes and AMD's library.

#include "vulkan_internal.h"

#include "graphics/fsr/fsr.h"
#include "graphics/fsr/fsr_vulkan.h"

#include "fidelityfx/api/include/vk/ffx_api_vk.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace lcs::graphics::vulkan {

namespace {

constexpr VkFormat kMotionFormat = VK_FORMAT_R16G16_SFLOAT;
constexpr VkFormat kDepthCopyFormat = VK_FORMAT_R32_SFLOAT;
constexpr VkFormat kOutputFormat = VK_FORMAT_R8G8B8A8_UNORM;

// Also what a frame the upscaler could not take is shown with.
constexpr const char* kEnlargePS = R"(
    Texture2D scene_tex : register(t0);
    SamplerState lin_clamp : register(s0);
    struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
    float4 main(VSOut i) : SV_TARGET { return float4(scene_tex.SampleLevel(lin_clamp, i.uv, 0.0f).rgb, 1.0f); }
)";

struct MoverPipeline {
    uint64_t key = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
};

struct UpscalerState {
    VkDeviceContext device{};
    ffxCreateBackendVKDesc backend{};
#ifdef LCS_HAVE_PE_LOADER
    fsr::Upscaler library{L"amd_fidelityfx_upscaler_vk.dll", &device, &backend.header, &fsrvk::import};
#else
    fsr::Upscaler library{L"amd_fidelityfx_loader_vk.dll", &device, &backend.header};
#endif
    fsr::SceneMotion motion;
    std::vector<MoverDraw> movers;
    VulkanTexture scene_depth_view, motion_vectors, depth, output;
    VkPipeline camera_pipe = VK_NULL_HANDLE, depth_pipe = VK_NULL_HANDLE, enlarge_pipe = VK_NULL_HANDLE;
    VkFormat enlarge_format = VK_FORMAT_UNDEFINED;
    std::vector<MoverPipeline> mover_pipes;
    bool depth_kept = false;       // `depth` has this frame's already
    fsr::SkinnedConstants skinned; // too large for the stack of a guest thread
    uint64_t last_frame = 0;       // that was upscaled
};
UpscalerState g_fsr;

const bool s_trace = [] { // LCS_FSR_TRACE=1: what the motion vectors are made of, every 120 frames
    const char* e = std::getenv("LCS_FSR_TRACE");
    return e && *e && *e != '0';
}();

uint64_t mover_key(const MoverDraw& m) {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ULL; };
    mix(m.topology);
    for (uint32_t i = 0; i < (m.skinned ? 3u : 1u); ++i) {
        mix(m.formats[i]);
        mix((uint64_t{m.bindings[i].stride} << 1) | m.bindings[i].inputRate);
    }
    return h;
}

// The HLSL type a vertex attribute of the format is read as.
const char* shader_type(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R16G16_SINT:
        case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R8G8B8A8_SINT: return "int4";
        case VK_FORMAT_R16G16_UINT:
        case VK_FORMAT_R16G16B16A16_UINT:
        case VK_FORMAT_R8G8B8A8_UINT: return "uint4";
        default: return "float4";
    }
}

VkPipeline mover_pipeline(const MoverDraw& m) {
    const uint64_t key = mover_key(m);
    for (const MoverPipeline& p : g_fsr.mover_pipes)
        if (p.key == key) return p.pipeline;
    std::string vs = "#define ATTR(n) [[vk::location(n)]]\n#define POSITION_T " + std::string(shader_type(m.formats[0])) + "\n";
    if (m.skinned) {
        vs += "#define BONES_T " + std::string(shader_type(m.formats[1])) + "\n";
        vs += "#define WEIGHTS_T " + std::string(shader_type(m.formats[2])) + "\n";
    }
    vs += fsr::kMoverVS;
    const uint32_t n = m.skinned ? 3u : 1u;
    VkVertexInputAttributeDescription attrs[3]{};
    for (uint32_t i = 0; i < n; ++i) attrs[i] = {i, i, m.formats[i], 0};
    const VkPipeline p = create_postprocess_pipeline(vs.c_str(), fsr::kMoverPS, "fsr_mover", kMotionFormat, m.topology, false,
                                                     m.bindings, n, attrs, n);
    g_fsr.mover_pipes.push_back({key, p}); // also a failed one: not tried again
    return p;
}

void draw_movers(VkCommandBuffer cmd) {
    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    VulkanTexture* textures[kMaxSamplers];
    VkSampler samplers[kMaxSamplers];
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        textures[i] = i ? &g_vk.white_tex : &g_fsr.depth;
        samplers[i] = g_vk.pp_linear_clamp_sampler;
    }
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = g_fsr.motion_vectors.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {g_fsr.motion_vectors.width, g_fsr.motion_vectors.height}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &color;
    bool open = false;
    uint32_t drawn = 0;
    VkPipeline bound = VK_NULL_HANDLE;
    for (const MoverDraw& m : g_fsr.movers) {
        fsr::MoverConstants rigid;
        const void* constants = &rigid;
        size_t bytes = sizeof(rigid);
        if (m.skinned) {
            if (!g_fsr.motion.mover(m.index, g_fsr.skinned)) continue;
            constants = &g_fsr.skinned;
            bytes = sizeof(g_fsr.skinned);
        } else if (!g_fsr.motion.mover(m.index, rigid)) {
            continue;
        }
        const VkPipeline pipeline = mover_pipeline(m);
        const VulkanUploadSlice ubo = alloc_upload_slice(f, bytes, uniform_alignment());
        if (!pipeline || !ubo.cpu_ptr) continue;
        std::memcpy(ubo.cpu_ptr, constants, bytes);
        const VkDescriptorSet set = get_or_alloc_desc_set(f, textures, samplers, ubo.buffer, static_cast<uint32_t>(bytes), 0);
        if (!set) continue;
        if (!open) {
            open = true;
            vkCmdBeginRendering(cmd, &ri);
            const fsr::CameraConstants& c = g_fsr.motion.camera();
            const VkViewport vp{c.view[0] + c.jitter[0], c.view[1] + c.jitter[1] + c.view[3], c.view[2], -c.view[3], 0.0f, 1.0f};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &ri.renderArea);
        }
        if (pipeline != bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound = pipeline);
        const uint32_t offset = static_cast<uint32_t>(ubo.offset);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeline_layout, 0, 1, &set, 1, &offset);
        ++drawn;
        vkCmdBindVertexBuffers(cmd, 0, m.skinned ? 3u : 1u, m.buffers, m.offsets);
        if (m.index_buffer) {
            vkCmdBindIndexBuffer(cmd, m.index_buffer, m.index_offset, m.index_type);
            vkCmdDrawIndexed(cmd, m.count, 1, 0, 0, 0);
        } else {
            vkCmdDraw(cmd, m.count, 1, m.first_vertex, 0);
        }
    }
    if (open) vkCmdEndRendering(cmd);
    if (s_trace && g_vk.total_frames % 120 == 0) {
        const fsr::Lens& l = g_fsr.motion.lens();
        std::cerr << "[FSR] frame " << g_vk.total_frames << ": " << g_fsr.movers.size() << " meshes that can move, " << drawn
                  << " moved; near " << l.near_m << " far " << l.far_m << " fov " << l.fov_y << (g_fsr.motion.cut() ? "; cut" : "") << "\n";
    }
}

FfxApiResource native(const VulkanTexture& t, VkImageUsageFlags usage, uint32_t state) {
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = t.format;
    ci.extent = {t.width, t.height, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.usage = usage;
    return ffxApiGetResourceVK(reinterpret_cast<void*>(t.image), ffxApiGetImageResourceDescriptionVK(t.image, ci, 0), state);
}

void memory_barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 src, VkPipelineStageFlags2 dst) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = src;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = dst;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &di);
}

void copy_depth(VkCommandBuffer cmd) {
    transition_texture(cmd, g_vk.scene_depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition_texture(cmd, g_fsr.depth, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    draw_pass({g_fsr.depth.view, {g_fsr.depth.width, g_fsr.depth.height}}, g_fsr.depth_pipe, "", 0, &g_fsr.scene_depth_view, nullptr,
              nullptr, false);
    transition_texture(cmd, g_fsr.depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_fsr.depth_kept = true;
}

// The motion vectors, the depth and the upscaling, into g_fsr.output.
bool record_upscale(VkCommandBuffer cmd) {
    if (!g_fsr.motion.finish()) return false;
    fsr::UpscaleDesc d;
    d.version = g_vk.scene.upscaler == 4 ? fsr::Version::Fsr4 : fsr::Version::Fsr3;
    d.renderWidth = g_vk.scene_color.width;
    d.renderHeight = g_vk.scene_color.height;
    d.outputWidth = g_fsr.output.width;
    d.outputHeight = g_fsr.output.height;
    d.jitterX = g_fsr.motion.jitter().x;
    d.jitterY = g_fsr.motion.jitter().y;
    d.sharpness = g_vk.upscaler_sharpness;
    d.cameraNear = g_fsr.motion.lens().near_m;
    d.cameraFar = g_fsr.motion.lens().far_m;
    d.cameraFovY = g_fsr.motion.lens().fov_y;
    d.reset = g_fsr.motion.cut() || g_fsr.last_frame + 1 != g_vk.total_frames;
    static const bool s_debug_view = [] {
        const char* e = std::getenv("LCS_FSR_VIEW");
        return e && *e && *e != '0';
    }();
    d.debugView = s_debug_view;
    if (!g_fsr.library.prepare(d, [] { vkDeviceWaitIdle(g_vk.device); })) return false;

    if (!g_fsr.depth_kept) copy_depth(cmd);
    transition_texture(cmd, g_vk.scene_color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition_texture(cmd, g_fsr.motion_vectors, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const VkExtent2D extent{d.renderWidth, d.renderHeight};
    const fsr::CameraConstants& camera = g_fsr.motion.camera();
    draw_pass({g_fsr.motion_vectors.view, extent}, g_fsr.camera_pipe, &camera, sizeof(camera), &g_fsr.depth, nullptr, nullptr, false);
    transition_texture(cmd, g_fsr.motion_vectors, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL); // (one pass after the other)
    draw_movers(cmd);
    transition_texture(cmd, g_fsr.motion_vectors, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition_texture(cmd, g_fsr.output, VK_IMAGE_LAYOUT_GENERAL);

    d.frameMs = g_fsr.motion.end();
    memory_barrier(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    const bool ok = g_fsr.library.record(
        cmd, d, native(g_vk.scene_color, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ), native(g_fsr.depth, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ),
        native(g_fsr.motion_vectors, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ),
        native(g_fsr.output, VK_IMAGE_USAGE_STORAGE_BIT, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS));
    memory_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    if (ok) g_fsr.last_frame = g_vk.total_frames;
    return ok;
}

} // namespace

void set_upscaler_backend() {
    g_fsr.device = {g_vk.device, g_vk.physical_device, fsrvk::deviceProcAddr()};
    g_fsr.backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    g_fsr.backend.deviceContext = g_fsr.device;
}

bool vulkan_upscaler_available(int upscaler) {
    if (!g_vk.initialized || (upscaler != 3 && upscaler != 4)) return false;
    return g_fsr.library.available(upscaler == 4 ? fsr::Version::Fsr4 : fsr::Version::Fsr3);
}

bool create_upscaler_targets(const gfx::SceneQuality& q) {
    if (!vulkan_upscaler_available(static_cast<int>(q.upscaler))) {
        std::cout << "[Vulkan] FSR " << (q.upscaler == 4 ? "4.1" : "3.1") << " is not available here: the scene is drawn without it.\n" << std::flush;
        return false;
    }
    const VkExtent2D e = g_vk.main_extent;
    const uint32_t w = fsr::render_size(e.width, q.quality), h = fsr::render_size(e.height, q.quality);
    constexpr VkImageUsageFlags kDrawn = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!create_texture_image(g_vk.scene_color, w, h, 1, g_vk.swapchain_format, kDrawn) ||
        !create_texture_image(g_vk.scene_depth, w, h, 1, g_vk.depth_format,
                              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !create_depth_sample_view(g_vk.scene_depth, g_fsr.scene_depth_view) ||
        !create_texture_image(g_fsr.motion_vectors, w, h, 1, kMotionFormat, kDrawn) ||
        !create_texture_image(g_fsr.depth, w, h, 1, kDepthCopyFormat, kDrawn) ||
        !create_texture_image(g_fsr.output, e.width, e.height, 1, kOutputFormat, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) {
        std::cerr << "[Vulkan] No memory for FSR's pictures.\n";
        return false;
    }
    constexpr VkPrimitiveTopology kStrip = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    if (!g_fsr.camera_pipe)
        g_fsr.camera_pipe = create_postprocess_pipeline(kFullscreenVS, fsr::kCameraMotionPS, "fsr_camera", kMotionFormat, kStrip, false);
    if (!g_fsr.depth_pipe)
        g_fsr.depth_pipe = create_postprocess_pipeline(kFullscreenVS, fsr::kDepthCopyPS, "fsr_depth", kDepthCopyFormat, kStrip, false);
    if (g_fsr.enlarge_format != g_vk.swapchain_format) {
        if (g_fsr.enlarge_pipe) defer_destroy({.pipeline = g_fsr.enlarge_pipe});
        g_fsr.enlarge_pipe = create_postprocess_pipeline(kFullscreenVS, kEnlargePS, "fsr_enlarge", g_vk.swapchain_format, kStrip, false);
        g_fsr.enlarge_format = g_vk.swapchain_format;
    }
    if (!g_fsr.camera_pipe || !g_fsr.depth_pipe || !g_fsr.enlarge_pipe) return false;
    g_fsr.motion.forget();
    std::cout << "[Vulkan] Scene: FSR " << (q.upscaler == 4 ? "4.1" : "3.1") << ", " << w << "x" << h << " to " << e.width << "x" << e.height
              << "\n" << std::flush;
    return true;
}

void retire_upscaler_targets() {
    if (g_fsr.scene_depth_view.view) defer_destroy({.view = g_fsr.scene_depth_view.view});
    g_fsr.scene_depth_view = {};
    retire_texture_image(g_fsr.motion_vectors);
    retire_texture_image(g_fsr.depth);
    retire_texture_image(g_fsr.output);
    g_fsr.movers.clear();
}

void destroy_upscaler() {
    g_fsr.library.destroy();
    for (VkPipeline* p : {&g_fsr.camera_pipe, &g_fsr.depth_pipe, &g_fsr.enlarge_pipe}) {
        if (*p) vkDestroyPipeline(g_vk.device, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    g_fsr.enlarge_format = VK_FORMAT_UNDEFINED;
    for (const MoverPipeline& p : g_fsr.mover_pipes)
        if (p.pipeline) vkDestroyPipeline(g_vk.device, p.pipeline, nullptr);
    g_fsr.mover_pipes.clear();
}

void begin_upscaler_scene() {
    g_fsr.depth_kept = false;
    g_fsr.movers.clear();
    g_fsr.motion.begin(g_vk.scene_color.width, g_vk.scene_color.height, g_vk.scene.quality);
}

void keep_scene_depth() {
    if (g_fsr.depth_kept || !g_fsr.motion.has_camera()) return; // the clear a frame begins with
    end_rendering_if_active();
    copy_depth(g_vk.frames[g_vk.frame_idx].cmd);
}

fsr::SceneMotion& scene_motion() { return g_fsr.motion; }
void add_mover_draw(const MoverDraw& draw) { g_fsr.movers.push_back(draw); }

void upscale_scene(const MainTarget& main) {
    const VkCommandBuffer cmd = g_vk.frames[g_vk.frame_idx].cmd;
    g_vk.scene_expected = g_fsr.motion.has_camera();
    const bool upscaled = record_upscale(cmd);
    VulkanTexture& picture = upscaled ? g_fsr.output : g_vk.scene_color;
    transition_texture(cmd, picture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    begin_main_pass_target(main);
    draw_pass({main.view, g_vk.main_extent}, g_fsr.enlarge_pipe, "", 0, &picture, nullptr, nullptr, false);
}

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
