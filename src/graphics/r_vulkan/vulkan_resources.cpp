#if defined(LCS_ENABLE_VULKAN)

#include "vulkan_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>

namespace lcs::graphics::vulkan {

namespace {

constexpr uint32_t kGlAlpha = 0x1906;
constexpr uint32_t kGlRgb = 0x1907;
constexpr uint32_t kGlRgba = 0x1908;
constexpr uint32_t kGlLuminance = 0x1909;
constexpr uint32_t kGlLuminanceAlpha = 0x190A;
constexpr uint32_t kGlUnsignedShort4444 = 0x8033;
constexpr uint32_t kGlUnsignedShort5551 = 0x8034;
constexpr uint32_t kGlUnsignedShort565 = 0x8363;

void convert_gl_pixels_to_rgba8(uint32_t width, uint32_t height,
                                uint32_t format, uint32_t type,
                                const void* pixels, std::vector<uint8_t>& out_rgba) {
    const size_t count = static_cast<size_t>(width) * height;
    out_rgba.resize(count * 4);
    if (!pixels) {
        std::memset(out_rgba.data(), 0, out_rgba.size());
        return;
    }
    const auto* src8 = static_cast<const uint8_t*>(pixels);
    const auto* src16 = static_cast<const uint16_t*>(pixels);
    uint8_t* dst = out_rgba.data();

    if (type == kGlUnsignedShort565) {
        for (size_t i = 0; i < count; ++i) {
            uint16_t p = src16[i];
            dst[i * 4 + 0] = static_cast<uint8_t>(((p >> 11) & 0x1F) * 255 / 31);
            dst[i * 4 + 1] = static_cast<uint8_t>(((p >> 5) & 0x3F) * 255 / 63);
            dst[i * 4 + 2] = static_cast<uint8_t>((p & 0x1F) * 255 / 31);
            dst[i * 4 + 3] = 255;
        }
        return;
    }
    if (type == kGlUnsignedShort4444) {
        for (size_t i = 0; i < count; ++i) {
            uint16_t p = src16[i];
            dst[i * 4 + 0] = static_cast<uint8_t>(((p >> 12) & 0xF) * 17);
            dst[i * 4 + 1] = static_cast<uint8_t>(((p >> 8) & 0xF) * 17);
            dst[i * 4 + 2] = static_cast<uint8_t>(((p >> 4) & 0xF) * 17);
            dst[i * 4 + 3] = static_cast<uint8_t>((p & 0xF) * 17);
        }
        return;
    }
    if (type == kGlUnsignedShort5551) {
        for (size_t i = 0; i < count; ++i) {
            uint16_t p = src16[i];
            dst[i * 4 + 0] = static_cast<uint8_t>(((p >> 11) & 0x1F) * 255 / 31);
            dst[i * 4 + 1] = static_cast<uint8_t>(((p >> 6) & 0x1F) * 255 / 31);
            dst[i * 4 + 2] = static_cast<uint8_t>(((p >> 1) & 0x1F) * 255 / 31);
            dst[i * 4 + 3] = (p & 1) ? 255 : 0;
        }
        return;
    }

    if (format == kGlRgba) {
        std::memcpy(dst, src8, count * 4);
    } else if (format == kGlRgb) {
        for (size_t i = 0; i < count; ++i) {
            dst[i * 4 + 0] = src8[i * 3 + 0];
            dst[i * 4 + 1] = src8[i * 3 + 1];
            dst[i * 4 + 2] = src8[i * 3 + 2];
            dst[i * 4 + 3] = 255;
        }
    } else if (format == kGlLuminanceAlpha) {
        for (size_t i = 0; i < count; ++i) {
            uint8_t l = src8[i * 2 + 0];
            dst[i * 4 + 0] = l;
            dst[i * 4 + 1] = l;
            dst[i * 4 + 2] = l;
            dst[i * 4 + 3] = src8[i * 2 + 1];
        }
    } else if (format == kGlLuminance) {
        for (size_t i = 0; i < count; ++i) {
            uint8_t l = src8[i];
            dst[i * 4 + 0] = l;
            dst[i * 4 + 1] = l;
            dst[i * 4 + 2] = l;
            dst[i * 4 + 3] = 255;
        }
    } else if (format == kGlAlpha) {
        for (size_t i = 0; i < count; ++i) {
            dst[i * 4 + 0] = 255;
            dst[i * 4 + 1] = 255;
            dst[i * 4 + 2] = 255;
            dst[i * 4 + 3] = src8[i];
        }
    } else {
        std::memcpy(dst, src8, count * 4);
    }
}

VkSamplerAddressMode gl_wrap_to_vk(uint32_t wrap) {
    switch (wrap) {
        case 0x812F: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 0x8370: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default:     return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

bool is_read_only_layout(VkImageLayout layout) {
    return layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
}

struct LayoutScope {
    VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_NONE;
    VkAccessFlags2 access = VK_ACCESS_2_NONE;
};

// Who touches an image while it is in a layout.
LayoutScope layout_scope(VkImageLayout layout) {
    switch (layout) {
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            return {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
        case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
            return {}; // the presentation engine synchronises through the semaphores
        default:
            return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    }
}

bool create_upload_chunk(size_t capacity, UploadChunk& out) {
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = capacity;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    aci.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo info{};
    if (!vk_check(vmaCreateBuffer(g_vk.allocator, &bci, &aci, &out.buffer, &out.alloc, &info), "upload chunk")) {
        return false;
    }
    out.mapped = static_cast<uint8_t*>(info.pMappedData);
    out.capacity = capacity;
    out.offset = 0;
    return true;
}

// Writes the whole mip chain of a texture. Needs an open frame: the copy runs before the frame's draws.
void record_texture_pixels(VulkanTexture& tex, uint32_t width, uint32_t height,
                           const uint8_t* rgba, size_t bytes, uint32_t mip_levels) {
    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    const VulkanUploadSlice slice = alloc_upload_slice(f, bytes, 16);
    if (!slice.cpu_ptr) return;

    const bool reuse = tex.image != VK_NULL_HANDLE && !tex.is_depth && tex.width == width && tex.height == height &&
                       tex.mip_levels == mip_levels && tex.last_used_frame != g_vk.total_frames;
    if (!reuse) {
        retire_texture_image(tex);
        if (!create_texture_image(tex, width, height, mip_levels, VK_FORMAT_R8G8B8A8_UNORM,
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
            return;
        }
    }
    std::memcpy(slice.cpu_ptr, rgba, bytes);

    const VkCommandBuffer cmd = frame_upload_cmd();
    transition_texture(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copies[16]{};
    uint32_t copy_count = 0;
    size_t offset = 0;
    uint32_t mw = width;
    uint32_t mh = height;
    for (uint32_t m = 0; m < std::min<uint32_t>(mip_levels, 16u); ++m) {
        const size_t level_bytes = static_cast<size_t>(mw) * mh * 4;
        if (offset + level_bytes > bytes) break;
        VkBufferImageCopy& reg = copies[copy_count++];
        reg.bufferOffset = slice.offset + offset;
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
        reg.imageExtent = {mw, mh, 1};
        offset += level_bytes;
        mw = std::max(1u, mw >> 1);
        mh = std::max(1u, mh >> 1);
    }
    if (copy_count > 0) {
        vkCmdCopyBufferToImage(cmd, slice.buffer, tex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy_count, copies);
    }
    transition_texture(cmd, tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void upload_texture_pixels(uint32_t tex_id, VulkanTexture& tex, uint32_t width, uint32_t height,
                           std::vector<uint8_t>&& rgba, uint32_t mip_levels) {
    if (rgba.size() < static_cast<size_t>(width) * height * 4) return;
    mip_levels = std::max<uint32_t>(1u, mip_levels);
    if (g_vk.frame_active) {
        tex.pending_rgba.clear();
        record_texture_pixels(tex, width, height, rgba.data(), rgba.size(), mip_levels);
        return;
    }
    if (tex.pending_rgba.empty()) g_vk.pending_textures.push_back(tex_id);
    tex.pending_rgba = std::move(rgba);
    tex.pending_width = width;
    tex.pending_height = height;
    tex.pending_mips = mip_levels;
}

VulkanTexture* find_texture(uint32_t tex_id) {
    if (tex_id < g_vk.tex_ptrs.size()) return g_vk.tex_ptrs[tex_id];
    if (tex_id < kDenseIdLimit) return nullptr;
    const auto it = g_vk.textures.find(tex_id);
    return (it != g_vk.textures.end()) ? it->second.get() : nullptr;
}

VulkanTexture* ensure_texture_slot(uint32_t tex_id) {
    if (tex_id < g_vk.tex_ptrs.size() && g_vk.tex_ptrs[tex_id]) {
        return g_vk.tex_ptrs[tex_id];
    }
    auto& ptr = g_vk.textures[tex_id];
    if (!ptr) {
        ptr = std::make_unique<VulkanTexture>();
        ptr->id = tex_id;
    }
    if (tex_id < kDenseIdLimit) {
        if (tex_id >= g_vk.tex_ptrs.size()) {
            g_vk.tex_ptrs.resize(static_cast<size_t>(tex_id) + 256, nullptr);
        }
        g_vk.tex_ptrs[tex_id] = ptr.get();
    }
    return ptr.get();
}

void retire_gpu_buffer(CachedGpuBuffer& cb) {
    if (!cb.buffer) return;
    DeferredDestroy d{};
    d.buffer = cb.buffer;
    d.alloc = cb.alloc;
    defer_destroy(d);
    cb.buffer = VK_NULL_HANDLE;
    cb.alloc = VK_NULL_HANDLE;
    cb.size = 0;
}

void destroy_objects(const DeferredDestroy& d) {
    if (d.pipeline) vkDestroyPipeline(g_vk.device, d.pipeline, nullptr);
    if (d.shader) vkDestroyShaderModule(g_vk.device, d.shader, nullptr);
    if (d.view) vkDestroyImageView(g_vk.device, d.view, nullptr);
    if (d.image) {
        vmaDestroyImage(g_vk.allocator, d.image, d.alloc);
    } else if (d.buffer) {
        vmaDestroyBuffer(g_vk.allocator, d.buffer, d.alloc);
    }
}

} // namespace

bool create_allocator() {
    VmaVulkanFunctions fns{};
    fns.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    fns.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo ci{};
    ci.flags = VMA_ALLOCATOR_CREATE_EXTERNALLY_SYNCHRONIZED_BIT;
    if (g_vk.has_memory_budget) ci.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
    ci.physicalDevice = g_vk.physical_device;
    ci.device = g_vk.device;
    ci.instance = g_vk.instance;
    ci.pVulkanFunctions = &fns;
    ci.vulkanApiVersion = VK_API_VERSION_1_3;
    return vk_check(vmaCreateAllocator(&ci, &g_vk.allocator), "vmaCreateAllocator");
}

void destroy_allocator() {
    if (!g_vk.allocator) return;
    vmaDestroyAllocator(g_vk.allocator);
    g_vk.allocator = VK_NULL_HANDLE;
}

VulkanUploadSlice alloc_upload_slice(FrameContext& frame, size_t size, size_t alignment) {
    VulkanUploadSlice s{};
    if (size == 0) return s;
    const size_t align = std::max<size_t>(alignment, 16);
    for (;;) {
        if (frame.chunk_idx < frame.chunks.size()) {
            UploadChunk& c = frame.chunks[frame.chunk_idx];
            const size_t off = (c.offset + align - 1) & ~(align - 1);
            if (off + size <= c.capacity) {
                c.offset = off + size;
                s.buffer = c.buffer;
                s.offset = off;
                s.cpu_ptr = c.mapped + off;
                s.size = size;
                return s;
            }
            ++frame.chunk_idx;
            continue;
        }
        UploadChunk c{};
        if (!create_upload_chunk(std::max(kUploadChunkBytes, size), c)) return s;
        frame.chunks.push_back(c);
    }
}

void begin_frame_uploads(FrameContext& frame) {
    // A busy frame (a new island) grows the uploads; the extra chunks go after five quiet seconds or so.
    if (frame.chunks.size() > 1 && frame.chunk_idx + 1 < frame.chunks.size()) {
        if (++frame.idle_chunk_frames > 150) {
            reset_descriptor_sets(frame); // some point to it, and a later chunk may get the same handle
            vmaDestroyBuffer(g_vk.allocator, frame.chunks.back().buffer, frame.chunks.back().alloc);
            frame.chunks.pop_back();
            frame.idle_chunk_frames = 0;
        }
    } else {
        frame.idle_chunk_frames = 0;
    }
    for (UploadChunk& c : frame.chunks) c.offset = 0;
    frame.chunk_idx = 0;
    upload_color_grading(frame); // first: the descriptor sets kept from earlier frames point to it

    for (const uint32_t id : g_vk.pending_textures) {
        VulkanTexture* tex = find_texture(id);
        if (!tex || tex->pending_rgba.empty()) continue;
        record_texture_pixels(*tex, tex->pending_width, tex->pending_height,
                              tex->pending_rgba.data(), tex->pending_rgba.size(), tex->pending_mips);
        std::vector<uint8_t>().swap(tex->pending_rgba);
    }
    g_vk.pending_textures.clear();
}

void destroy_upload_chunks(FrameContext& frame) {
    for (const UploadChunk& c : frame.chunks) vmaDestroyBuffer(g_vk.allocator, c.buffer, c.alloc);
    frame.chunks.clear();
    frame.chunk_idx = 0;
}

VkCommandBuffer frame_upload_cmd() {
    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    if (!f.upload_cmd_open) {
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(f.upload_cmd, &bi), "vkBeginCommandBuffer (uploads)");
        f.upload_cmd_open = true;
    }
    return f.upload_cmd;
}

void transition_image_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
                             VkImageLayout old_layout, VkImageLayout new_layout,
                             uint32_t mip_levels) {
    if (image == VK_NULL_HANDLE || (old_layout == new_layout && is_read_only_layout(old_layout))) return;

    // An image that stays an attachment still needs the barrier: two passes in a row write to it.
    const LayoutScope dst = layout_scope(new_layout);
    LayoutScope src = layout_scope(old_layout);
    if (old_layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        // Nothing to keep; the same stage chains with the wait on the swapchain image's semaphore.
        src = {dst.stage, VK_ACCESS_2_NONE};
    }

    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = src.stage;
    barrier.srcAccessMask = src.access;
    barrier.dstStageMask = dst.stage;
    barrier.dstAccessMask = dst.access;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, 0, mip_levels, 0, 1};
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);
}

void transition_texture(VkCommandBuffer cmd, VulkanTexture& tex, VkImageLayout new_layout) {
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    if (tex.is_depth) {
        aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        if (tex.format != VK_FORMAT_D32_SFLOAT) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    transition_image_layout(cmd, tex.image, aspect, tex.layout, new_layout, tex.mip_levels);
    tex.layout = new_layout;
}

static uint32_t next_view_serial() {
    static uint32_t s_next_serial = 0;
    return ++s_next_serial;
}

bool create_depth_sample_view(const VulkanTexture& depth, VulkanTexture& out) {
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = depth.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = depth.format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (!vk_check(vkCreateImageView(g_vk.device, &vci, nullptr, &out.view), "vkCreateImageView")) return false;
    out.view_serial = next_view_serial();
    out.width = depth.width;
    out.height = depth.height;
    out.format = depth.format;
    return true;
}

bool create_texture_image(VulkanTexture& tex, uint32_t width, uint32_t height, uint32_t mip_levels,
                          VkFormat format, VkImageUsageFlags usage, uint32_t samples) {
    const bool depth = (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {width, height, 1};
    ici.mipLevels = mip_levels;
    ici.arrayLayers = 1;
    ici.samples = static_cast<VkSampleCountFlagBits>(samples);
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (depth || width >= 1024 || height >= 1024) aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    if (!vk_check(vmaCreateImage(g_vk.allocator, &ici, &aci, &tex.image, &tex.alloc, nullptr), "vmaCreateImage")) {
        tex.image = VK_NULL_HANDLE;
        tex.alloc = VK_NULL_HANDLE;
        return false;
    }

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = tex.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    if (depth) {
        aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        if (format != VK_FORMAT_D32_SFLOAT) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    vci.subresourceRange = {aspect, 0, mip_levels, 0, 1};
    if (!vk_check(vkCreateImageView(g_vk.device, &vci, nullptr, &tex.view), "vkCreateImageView")) {
        vmaDestroyImage(g_vk.allocator, tex.image, tex.alloc);
        tex.image = VK_NULL_HANDLE;
        tex.alloc = VK_NULL_HANDLE;
        tex.view = VK_NULL_HANDLE;
        return false;
    }
    tex.view_serial = next_view_serial();
    tex.width = width;
    tex.height = height;
    tex.mip_levels = mip_levels;
    tex.format = format;
    tex.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    tex.is_depth = depth;
    tex.cached_sampler = VK_NULL_HANDLE; // the sampler depends on the mip chain
    tex.last_used_frame = kNeverUsed;
    return true;
}

void defer_destroy(const DeferredDestroy& objects) {
    g_vk.deferred_destroys.push_back(objects);
    g_vk.deferred_destroys.back().retire_frame = g_vk.total_frames + kFramesInFlight + 1;
}

void retire_texture_image(VulkanTexture& tex) {
    if (!tex.image) return;
    DeferredDestroy d{};
    d.image = tex.image;
    d.view = tex.view;
    d.alloc = tex.alloc;
    defer_destroy(d);
    tex.image = VK_NULL_HANDLE;
    tex.view = VK_NULL_HANDLE;
    tex.alloc = VK_NULL_HANDLE;
    tex.layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

bool create_main_depth(uint32_t width, uint32_t height) {
    retire_texture_image(g_vk.main_depth);
    // The game uses the stencil buffer. AMD has no 24-bit depth; every driver has one of the two.
    g_vk.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(g_vk.physical_device, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
        g_vk.depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
    }
    return create_texture_image(g_vk.main_depth, width, height, 1, g_vk.depth_format,
                                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
}

bool create_white_fallback_texture() {
    // Recorded with the first frame, before anything samples it.
    if (!create_texture_image(g_vk.white_tex, 1, 1, 1, VK_FORMAT_R8G8B8A8_UNORM,
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) {
        return false;
    }
    return true;
}

VkSampler get_or_create_sampler(VulkanTexture& tex) {
    // As in the Direct3D 12 backend: always linear filtering, anisotropic for mipmapped textures only.
    const int aniso = (tex.mip_levels > 1 && g_vk.has_anisotropy)
        ? std::clamp(g_vk.max_anisotropy, 1, static_cast<int>(g_vk.device_props.limits.maxSamplerAnisotropy)) : 1;
    // A scene drawn smaller than it is shown takes the mipmaps of the size it is shown at.
    const float bias = (tex.mip_levels > 1 && g_vk.scene.upscaler && g_vk.scene_open && g_vk.bound_fbo == 0)
        ? std::max(fsr::mip_bias(g_vk.scene.quality), -g_vk.device_props.limits.maxSamplerLodBias) : 0.0f;
    if (tex.cached_sampler != VK_NULL_HANDLE && tex.cached_aniso == aniso && tex.cached_mip_bias == bias) {
        return tex.cached_sampler;
    }

    SamplerKey key{};
    key.wrap_s = tex.wrap_s;
    key.wrap_t = tex.wrap_t;
    key.max_aniso = static_cast<uint32_t>(aniso);
    key.mip_bias = bias;

    VkSampler& sampler = g_vk.samplers[key];
    if (!sampler) {
        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = gl_wrap_to_vk(tex.wrap_s);
        sci.addressModeV = gl_wrap_to_vk(tex.wrap_t);
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.anisotropyEnable = (key.max_aniso > 1) ? VK_TRUE : VK_FALSE;
        sci.maxAnisotropy = static_cast<float>(key.max_aniso);
        sci.maxLod = VK_LOD_CLAMP_NONE;
        sci.mipLodBias = bias;
        if (!vk_check(vkCreateSampler(g_vk.device, &sci, nullptr, &sampler), "vkCreateSampler")) {
            sampler = VK_NULL_HANDLE;
            return VK_NULL_HANDLE;
        }
    }
    tex.cached_sampler = sampler;
    tex.cached_aniso = aniso;
    tex.cached_mip_bias = bias;
    return sampler;
}

// The texture as the open frame draws with it (a white one when it has no image yet).
VulkanTexture* get_or_ready_texture(uint32_t tex_id) {
    if (tex_id == 0) return &g_vk.white_tex;
    VulkanTexture* tex = find_texture(tex_id);
    if (!tex) return &g_vk.white_tex;
    if (tex->pending_job && g_vk.frame_active) {
        auto job = std::move(tex->pending_job);
        if (!job->done()) {
            lcs::graphics::TexturePipeline::instance().complete(*job);
        }
        if (job->ok && job->rgba && !job->rgba->empty()) {
            record_texture_pixels(*tex, job->width, job->height, job->rgba->data(), job->rgba->size(),
                                  std::max<uint32_t>(1u, job->mip_levels));
        }
    }
    if (tex->view == VK_NULL_HANDLE) return &g_vk.white_tex;
    tex->last_used_frame = g_vk.total_frames;
    return tex;
}

CachedGpuBuffer* get_or_upload_cached_buffer(uint32_t buf_id, uint64_t version,
                                             const uint8_t* data, size_t size) {
    if (!g_vk.frame_active || buf_id == 0 || !data || size == 0) return nullptr;
    CachedGpuBuffer* cb = nullptr;
    if (buf_id < g_vk.buf_ptrs.size()) {
        cb = g_vk.buf_ptrs[buf_id];
    } else if (buf_id >= kDenseIdLimit) {
        auto it = g_vk.gpu_buffers.find(buf_id);
        if (it != g_vk.gpu_buffers.end()) cb = it->second.get();
    }

    if (cb && cb->version == version && cb->size >= size && cb->buffer != VK_NULL_HANDLE) {
        return cb;
    }

    if (!cb) {
        auto& up = g_vk.gpu_buffers[buf_id];
        if (!up) {
            up = std::make_unique<CachedGpuBuffer>();
            up->id = buf_id;
        }
        cb = up.get();
        if (buf_id < kDenseIdLimit) {
            if (buf_id >= g_vk.buf_ptrs.size()) {
                g_vk.buf_ptrs.resize(static_cast<size_t>(buf_id) + 256, nullptr);
            }
            g_vk.buf_ptrs[buf_id] = cb;
        }
    }

    // New contents go to a new buffer: frames in flight may still read the old one.
    retire_gpu_buffer(*cb);

    const size_t alloc_sz = (size + 255u) & ~size_t(255u);
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = alloc_sz;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    // Video memory, written directly where the CPU can reach it (resizable BAR, integrated graphics) and
    // through a copy where it cannot.
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (!vk_check(vmaCreateBuffer(g_vk.allocator, &bci, &aci, &cb->buffer, &cb->alloc, &info), "vertex/index buffer")) {
        cb->buffer = VK_NULL_HANDLE;
        cb->alloc = VK_NULL_HANDLE;
        return nullptr;
    }
    if (info.pMappedData) {
        std::memcpy(info.pMappedData, data, size);
        vmaFlushAllocation(g_vk.allocator, cb->alloc, 0, VK_WHOLE_SIZE);
    } else {
        const VulkanUploadSlice slice = alloc_upload_slice(g_vk.frames[g_vk.frame_idx], size, 16);
        if (!slice.cpu_ptr) {
            retire_gpu_buffer(*cb);
            return nullptr;
        }
        std::memcpy(slice.cpu_ptr, data, size);
        const VkBufferCopy region{slice.offset, 0, size};
        vkCmdCopyBuffer(frame_upload_cmd(), slice.buffer, cb->buffer, 1, &region);
    }
    cb->size = alloc_sz;
    cb->version = version;
    return cb;
}

void notify_vulkan_buffer_deleted(uint32_t buf_id) {
    if (buf_id == 0) return;
    if (buf_id < g_vk.buf_ptrs.size()) {
        g_vk.buf_ptrs[buf_id] = nullptr;
    }
    auto it = g_vk.gpu_buffers.find(buf_id);
    if (it == g_vk.gpu_buffers.end()) return;
    retire_gpu_buffer(*it->second);
    g_vk.gpu_buffers.erase(it);
}

void upload_vulkan_texture(uint32_t tex_id, uint32_t width, uint32_t height,
                           uint32_t format, uint32_t type, const void* pixels, bool want_mips) {
    if (!g_vk.initialized || tex_id == 0 || width == 0 || height == 0) return;
    VulkanTexture* ptr = ensure_texture_slot(tex_id);
    ptr->pending_job.reset();

    const bool is_depth_fmt = (format == 0x1902 || format == 0x81A5 || format == 0x81A6 ||
                               format == 0x81A7 || format == 0x84F9);
    if (is_depth_fmt) {
        // A depth texture is a render target (the shadow map): the first pass on it clears it.
        ptr->pending_rgba.clear();
        if (!ptr->image || !ptr->is_depth || ptr->width != width || ptr->height != height) {
            retire_texture_image(*ptr);
            create_texture_image(*ptr, width, height, 1, VK_FORMAT_D32_SFLOAT,
                                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        }
        return;
    }

    std::vector<uint8_t> rgba;
    convert_gl_pixels_to_rgba8(width, height, format, type, pixels, rgba);
    uint32_t mips = 1;
    if (want_mips && pixels && width > 1 && height > 1) {
        mips = lcs::graphics::build_mip_chain(rgba, width, height);
    }
    upload_texture_pixels(tex_id, *ptr, width, height, std::move(rgba), mips);
}

void upload_vulkan_texture_rgba8(uint32_t tex_id, uint32_t width, uint32_t height,
                                 std::vector<uint8_t>&& rgba_pixels, uint32_t mip_levels) {
    if (!g_vk.initialized || tex_id == 0 || width == 0 || height == 0) return;
    VulkanTexture* ptr = ensure_texture_slot(tex_id);
    ptr->pending_job.reset();
    upload_texture_pixels(tex_id, *ptr, width, height, std::move(rgba_pixels), mip_levels);
}

void update_vulkan_texture_sub(uint32_t tex_id, int32_t xoffset, int32_t yoffset,
                               uint32_t width, uint32_t height,
                               uint32_t format, uint32_t type, const void* pixels) {
    if (!g_vk.initialized || tex_id == 0 || width == 0 || height == 0 || !pixels || xoffset < 0 || yoffset < 0) return;
    VulkanTexture* found = find_texture(tex_id);
    if (!found) return;
    VulkanTexture& tex = *found;
    const uint32_t x = static_cast<uint32_t>(xoffset);
    const uint32_t y = static_cast<uint32_t>(yoffset);
    std::vector<uint8_t> rgba;

    if (!tex.pending_rgba.empty()) {
        // The whole texture still waits for the next frame: change it there.
        if (x + width > tex.pending_width || y + height > tex.pending_height) return;
        convert_gl_pixels_to_rgba8(width, height, format, type, pixels, rgba);
        for (uint32_t row = 0; row < height; ++row) {
            std::memcpy(tex.pending_rgba.data() + (static_cast<size_t>(y + row) * tex.pending_width + x) * 4,
                        rgba.data() + static_cast<size_t>(row) * width * 4, static_cast<size_t>(width) * 4);
        }
        return;
    }
    if (!ensure_frame_open()) return;
    if (tex.pending_job) get_or_ready_texture(tex_id); // decoded pixels first, then the change
    if (!tex.image || tex.is_depth || x + width > tex.width || y + height > tex.height) return;
    convert_gl_pixels_to_rgba8(width, height, format, type, pixels, rgba);

    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    const VulkanUploadSlice slice = alloc_upload_slice(f, rgba.size(), 16);
    if (!slice.cpu_ptr) return;
    std::memcpy(slice.cpu_ptr, rgba.data(), rgba.size());

    // Draws already recorded keep the old pixels: the change goes between them and the next ones.
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (tex.last_used_frame == g_vk.total_frames) {
        end_rendering_if_active();
        cmd = f.cmd;
    } else {
        cmd = frame_upload_cmd();
    }
    transition_texture(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy reg{};
    reg.bufferOffset = slice.offset;
    reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    reg.imageOffset = {xoffset, yoffset, 0};
    reg.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(cmd, slice.buffer, tex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
    transition_texture(cmd, tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void upload_vulkan_texture_async(uint32_t tex_id, std::shared_ptr<lcs::graphics::TextureJob> job) {
    if (!g_vk.initialized || tex_id == 0 || !job) return;
    VulkanTexture* ptr = ensure_texture_slot(tex_id);
    ptr->pending_rgba.clear();
    ptr->pending_job = std::move(job);
}

void set_vulkan_texture_param(uint32_t tex_id, uint32_t pname, int32_t param) {
    if (!g_vk.initialized || tex_id == 0) return;
    VulkanTexture* ptr = ensure_texture_slot(tex_id);
    switch (pname) {
        case 0x2800: ptr->mag_filter = static_cast<uint32_t>(param); break;
        case 0x2801: ptr->min_filter = static_cast<uint32_t>(param); break;
        case 0x2802: ptr->wrap_s = static_cast<uint32_t>(param); ptr->cached_sampler = VK_NULL_HANDLE; break;
        case 0x2803: ptr->wrap_t = static_cast<uint32_t>(param); ptr->cached_sampler = VK_NULL_HANDLE; break;
        default: break;
    }
}

void delete_vulkan_texture(uint32_t tex_id) {
    if (tex_id < g_vk.tex_ptrs.size()) {
        g_vk.tex_ptrs[tex_id] = nullptr;
    }
    auto it = g_vk.textures.find(tex_id);
    if (it == g_vk.textures.end()) return;
    retire_texture_image(*it->second);
    g_vk.textures.erase(it);
}

void* create_vulkan_overlay_texture(const uint8_t* rgba, uint32_t width, uint32_t height) {
    if (!g_vk.frame_active || !rgba || width == 0 || height == 0) return nullptr;
    auto tex = std::make_unique<VulkanTexture>();
    record_texture_pixels(*tex, width, height, rgba, static_cast<size_t>(width) * height * 4, 1);
    return tex->view ? tex.release() : nullptr;
}

void* vulkan_overlay_texture_view(void* texture) {
    return texture ? static_cast<VulkanTexture*>(texture)->view : nullptr;
}

void* vulkan_overlay_sampler() {
    return g_vk.pp_linear_clamp_sampler;
}

void destroy_vulkan_overlay_texture(void* texture) {
    if (!texture) return;
    std::unique_ptr<VulkanTexture> tex(static_cast<VulkanTexture*>(texture));
    retire_texture_image(*tex);
}

bool record_readback(VkImage image, VkImageLayout& layout, VkFormat format, uint32_t width, uint32_t height,
                     std::function<void(const ReadbackJob&)> done) {
    if (!g_vk.frame_active || !image || width == 0 || height == 0) return false;
    ReadbackJob job{};
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = static_cast<VkDeviceSize>(width) * height * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (!vk_check(vmaCreateBuffer(g_vk.allocator, &bci, &aci, &job.buffer, &job.alloc, &info), "readback buffer")) {
        return false;
    }

    end_rendering_if_active();
    const VkCommandBuffer cmd = g_vk.frames[g_vk.frame_idx].cmd;
    const VkImageLayout before = layout;
    transition_image_layout(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, before, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy reg{};
    reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    reg.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, job.buffer, 1, &reg);
    transition_image_layout(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, before);

    VkMemoryBarrier2 to_host{};
    to_host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    to_host.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    to_host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    to_host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    to_host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &to_host;
    vkCmdPipelineBarrier2(cmd, &dep);

    job.frame = g_vk.total_frames;
    job.mapped = static_cast<const uint8_t*>(info.pMappedData);
    job.width = width;
    job.height = height;
    job.bgra = (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB);
    job.done = std::move(done);
    g_vk.readbacks.push_back(std::move(job));
    return true;
}

// Hands over the copies the GPU has finished (all of them when the device is idle).
void service_readbacks(bool all) {
    for (size_t i = 0; i < g_vk.readbacks.size();) {
        if (!all && g_vk.readbacks[i].frame + kFramesInFlight > g_vk.total_frames) {
            ++i;
            continue;
        }
        ReadbackJob job = std::move(g_vk.readbacks[i]);
        g_vk.readbacks.erase(g_vk.readbacks.begin() + static_cast<std::ptrdiff_t>(i));
        if (job.mapped && job.done && !g_vk.device_lost) {
            vmaInvalidateAllocation(g_vk.allocator, job.alloc, 0, VK_WHOLE_SIZE);
            job.done(job);
        }
        vmaDestroyBuffer(g_vk.allocator, job.buffer, job.alloc);
    }
}

void flush_deferred_destroys(uint64_t completed_frame) {
    while (!g_vk.deferred_destroys.empty() && g_vk.deferred_destroys.front().retire_frame <= completed_frame) {
        destroy_objects(g_vk.deferred_destroys.front());
        g_vk.deferred_destroys.pop_front();
    }
}

void destroy_all_resources() {
    if (!g_vk.device || !g_vk.allocator) return;
    service_readbacks(true);
    for (auto& [id, cb] : g_vk.gpu_buffers) retire_gpu_buffer(*cb);
    g_vk.gpu_buffers.clear();
    g_vk.buf_ptrs.clear();
    for (auto& [id, tex] : g_vk.textures) retire_texture_image(*tex);
    g_vk.textures.clear();
    g_vk.tex_ptrs.clear();
    g_vk.pending_textures.clear();
    retire_texture_image(g_vk.white_tex);
    retire_texture_image(g_vk.main_depth);
    retire_texture_image(g_vk.main_color);
    flush_deferred_destroys(UINT64_MAX);
    for (auto& [k, smp] : g_vk.samplers) {
        if (smp) vkDestroySampler(g_vk.device, smp, nullptr);
    }
    g_vk.samplers.clear();
}

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
