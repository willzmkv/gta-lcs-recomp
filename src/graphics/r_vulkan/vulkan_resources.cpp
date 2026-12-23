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

void retire_texture_gpu_handles(VulkanTexture& tex) {
    if (tex.image || tex.view || tex.memory) {
        DeferredDestroy d{};
        d.retire_frame = g_vk.total_frames + kFramesInFlight + 1;
        d.image = tex.image;
        d.view = tex.view;
        d.memory = tex.memory;
        g_vk.deferred_destroys.push_back(d);
        tex.image = VK_NULL_HANDLE;
        tex.view = VK_NULL_HANDLE;
        tex.memory = VK_NULL_HANDLE;
        tex.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
}

VkCommandBuffer begin_one_shot_cmd(VkCommandPool& out_pool) {
    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.queueFamilyIndex = g_vk.graphics_queue_family;
    pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    if (vkCreateCommandPool(g_vk.device, &pci, nullptr, &out_pool) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = out_pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(g_vk.device, &ai, &cmd);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    return cmd;
}

void end_one_shot_cmd(VkCommandPool pool, VkCommandBuffer cmd) {
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkQueueSubmit(g_vk.graphics_queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(g_vk.graphics_queue);
    vkDestroyCommandPool(g_vk.device, pool, nullptr);
}

void upload_rgba_mips_to_texture(VulkanTexture& tex, uint32_t width, uint32_t height,
                                 const uint8_t* rgba_data, size_t data_bytes, uint32_t mip_levels) {
    if (!g_vk.initialized || !g_vk.device || width == 0 || height == 0) return;
    mip_levels = std::max<uint32_t>(1u, mip_levels);

    const bool need_recreate = (tex.image == VK_NULL_HANDLE ||
                                tex.width != width ||
                                tex.height != height ||
                                tex.mip_levels != mip_levels);
    if (need_recreate) {
        retire_texture_gpu_handles(tex);

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {width, height, 1};
        ici.mipLevels = mip_levels;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        if (vkCreateImage(g_vk.device, &ici, nullptr, &tex.image) != VK_SUCCESS) {
            return;
        }
        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(g_vk.device, tex.image, &mr);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(g_vk.device, &mai, nullptr, &tex.memory) != VK_SUCCESS) {
            vkDestroyImage(g_vk.device, tex.image, nullptr);
            tex.image = VK_NULL_HANDLE;
            return;
        }
        vkBindImageMemory(g_vk.device, tex.image, tex.memory, 0);

        VkImageViewCreateInfo vci{};
        vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vci.image = tex.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = VK_FORMAT_R8G8B8A8_UNORM;
        vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vci.subresourceRange.baseMipLevel = 0;
        vci.subresourceRange.levelCount = mip_levels;
        vci.subresourceRange.baseArrayLayer = 0;
        vci.subresourceRange.layerCount = 1;
        if (vkCreateImageView(g_vk.device, &vci, nullptr, &tex.view) != VK_SUCCESS) {
            vkDestroyImage(g_vk.device, tex.image, nullptr);
            vkFreeMemory(g_vk.device, tex.memory, nullptr);
            tex.image = VK_NULL_HANDLE;
            tex.memory = VK_NULL_HANDLE;
            return;
        }
        tex.width = width;
        tex.height = height;
        tex.mip_levels = mip_levels;
        tex.format = VK_FORMAT_R8G8B8A8_UNORM;
        tex.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }

    if (!rgba_data || data_bytes == 0) {
        return;
    }

    // Use active frame command buffer if inside a frame, otherwise one-shot submit.
    bool use_frame_cmd = g_vk.frame_active;
    VkCommandPool tmp_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkBuffer staging_buf = VK_NULL_HANDLE;
    VkDeviceMemory staging_mem = VK_NULL_HANDLE;
    VkDeviceSize staging_off = 0;

    if (use_frame_cmd) {
        FrameContext& f = g_vk.frames[g_vk.frame_idx];
        if (f.upload_offset + data_bytes + 64 <= f.upload_capacity / 2) {
            end_rendering_if_active();
            VulkanUploadSlice slice = alloc_upload_slice(f, data_bytes, 16);
            if (slice.cpu_ptr) {
                std::memcpy(slice.cpu_ptr, rgba_data, data_bytes);
                staging_buf = slice.buffer;
                staging_off = slice.offset;
                cmd = f.cmd;
            } else {
                use_frame_cmd = false;
            }
        } else {
            use_frame_cmd = false;
        }
    }

    if (!use_frame_cmd) {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = data_bytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(g_vk.device, &bci, nullptr, &staging_buf) != VK_SUCCESS) return;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(g_vk.device, staging_buf, &mr);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_memory_type(
            mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(g_vk.device, &mai, nullptr, &staging_mem) != VK_SUCCESS) {
            vkDestroyBuffer(g_vk.device, staging_buf, nullptr);
            return;
        }
        vkBindBufferMemory(g_vk.device, staging_buf, staging_mem, 0);
        void* mapped = nullptr;
        vkMapMemory(g_vk.device, staging_mem, 0, data_bytes, 0, &mapped);
        std::memcpy(mapped, rgba_data, data_bytes);
        vkUnmapMemory(g_vk.device, staging_mem);
        staging_off = 0;
        cmd = begin_one_shot_cmd(tmp_pool);
    }

    transition_image_layout(cmd, tex.image, VK_IMAGE_ASPECT_COLOR_BIT,
                            tex.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mip_levels);

    std::vector<VkBufferImageCopy> copies;
    copies.reserve(mip_levels);
    size_t cur_off = 0;
    uint32_t mw = width;
    uint32_t mh = height;
    for (uint32_t m = 0; m < mip_levels; ++m) {
        const size_t level_bytes = static_cast<size_t>(mw) * mh * 4;
        if (cur_off + level_bytes > data_bytes) break;
        VkBufferImageCopy reg{};
        reg.bufferOffset = staging_off + cur_off;
        reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        reg.imageSubresource.mipLevel = m;
        reg.imageSubresource.baseArrayLayer = 0;
        reg.imageSubresource.layerCount = 1;
        reg.imageExtent = {mw, mh, 1};
        copies.push_back(reg);
        cur_off += level_bytes;
        mw = std::max(1u, mw >> 1);
        mh = std::max(1u, mh >> 1);
    }

    if (!copies.empty()) {
        vkCmdCopyBufferToImage(cmd, staging_buf, tex.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               static_cast<uint32_t>(copies.size()), copies.data());
    }

    transition_image_layout(cmd, tex.image, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, mip_levels);
    tex.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    ++g_vk.tex_uploads_this_frame;

    if (!use_frame_cmd) {
        end_one_shot_cmd(tmp_pool, cmd);
        vkDestroyBuffer(g_vk.device, staging_buf, nullptr);
        vkFreeMemory(g_vk.device, staging_mem, nullptr);
    }
}

VkSamplerAddressMode gl_wrap_to_vk(uint32_t wrap) {
    switch (wrap) {
        case 0x812F: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 0x8370: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default:     return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

} // namespace

uint32_t find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags properties) {
    for (uint32_t i = 0; i < g_vk.mem_props.memoryTypeCount; ++i) {
        if ((type_filter & (1u << i)) &&
            (g_vk.mem_props.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return 0;
}

bool create_upload_ring(FrameContext& frame, size_t capacity) {
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = capacity;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g_vk.device, &bci, nullptr, &frame.upload_buffer) != VK_SUCCESS) {
        return false;
    }
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(g_vk.device, frame.upload_buffer, &mr);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_memory_type(
        mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &frame.upload_memory) != VK_SUCCESS) {
        vkDestroyBuffer(g_vk.device, frame.upload_buffer, nullptr);
        frame.upload_buffer = VK_NULL_HANDLE;
        return false;
    }
    vkBindBufferMemory(g_vk.device, frame.upload_buffer, frame.upload_memory, 0);
    void* mapped = nullptr;
    if (vkMapMemory(g_vk.device, frame.upload_memory, 0, capacity, 0, &mapped) != VK_SUCCESS) {
        return false;
    }
    frame.upload_mapped = static_cast<uint8_t*>(mapped);
    frame.upload_capacity = capacity;
    frame.upload_offset = 0;
    return true;
}

void destroy_upload_ring(FrameContext& frame) {
    if (!g_vk.device) return;
    if (frame.upload_mapped) {
        vkUnmapMemory(g_vk.device, frame.upload_memory);
        frame.upload_mapped = nullptr;
    }
    if (frame.upload_buffer) {
        vkDestroyBuffer(g_vk.device, frame.upload_buffer, nullptr);
        frame.upload_buffer = VK_NULL_HANDLE;
    }
    if (frame.upload_memory) {
        vkFreeMemory(g_vk.device, frame.upload_memory, nullptr);
        frame.upload_memory = VK_NULL_HANDLE;
    }
    frame.upload_capacity = 0;
    frame.upload_offset = 0;
}

VulkanUploadSlice alloc_upload_slice(FrameContext& frame, size_t size, size_t alignment) {
    VulkanUploadSlice s{};
    if (!frame.upload_mapped || size == 0) return s;
    const size_t align = std::max<size_t>(alignment, 16);
    const size_t off = (frame.upload_offset + align - 1) & ~(align - 1);
    if (off + size > frame.upload_capacity) {
        return s;
    }
    frame.upload_offset = off + size;
    s.buffer = frame.upload_buffer;
    s.offset = off;
    s.cpu_ptr = frame.upload_mapped + off;
    s.size = size;
    return s;
}

void transition_image_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
                             VkImageLayout old_layout, VkImageLayout new_layout,
                             uint32_t mip_levels) {
    if (old_layout == new_layout || image == VK_NULL_HANDLE) return;

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = aspect;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = mip_levels;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;

    VkPipelineStageFlags src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkPipelineStageFlags dst_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    if (old_layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        barrier.srcAccessMask = 0;
        src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    } else if (old_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        src_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (old_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        src_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (old_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        src_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    } else if (old_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        src_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    } else if (old_layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
        barrier.srcAccessMask = 0;
        src_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    } else if (old_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        src_stage = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    }

    if (new_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        dst_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (new_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        dst_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (new_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        dst_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    } else if (new_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dst_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    } else if (new_layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
        barrier.dstAccessMask = 0;
        dst_stage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    } else if (new_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {
        barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dst_stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    }

    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

bool create_depth_target(uint32_t width, uint32_t height) {
    destroy_depth_target();
    if (width == 0 || height == 0) return false;

    // Pick supported depth-stencil format
    const VkFormat candidates[] = {
        VK_FORMAT_D24_UNORM_S8_UINT,
        VK_FORMAT_D32_SFLOAT_S8_UINT,
        VK_FORMAT_D32_SFLOAT
    };
    g_vk.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    for (VkFormat fmt : candidates) {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(g_vk.physical_device, fmt, &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            g_vk.depth_format = fmt;
            break;
        }
    }

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = g_vk.depth_format;
    ici.extent = {width, height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (vkCreateImage(g_vk.device, &ici, nullptr, &g_vk.depth_image) != VK_SUCCESS) return false;
    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(g_vk.device, g_vk.depth_image, &mr);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &g_vk.depth_memory) != VK_SUCCESS) return false;
    vkBindImageMemory(g_vk.device, g_vk.depth_image, g_vk.depth_memory, 0);

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = g_vk.depth_image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = g_vk.depth_format;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (g_vk.depth_format == VK_FORMAT_D24_UNORM_S8_UINT || g_vk.depth_format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
        vci.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(g_vk.device, &vci, nullptr, &g_vk.depth_view) != VK_SUCCESS) return false;
    g_vk.depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

void destroy_depth_target() {
    if (!g_vk.device) return;
    if (g_vk.depth_view) { vkDestroyImageView(g_vk.device, g_vk.depth_view, nullptr); g_vk.depth_view = VK_NULL_HANDLE; }
    if (g_vk.depth_image) { vkDestroyImage(g_vk.device, g_vk.depth_image, nullptr); g_vk.depth_image = VK_NULL_HANDLE; }
    if (g_vk.depth_memory) { vkFreeMemory(g_vk.device, g_vk.depth_memory, nullptr); g_vk.depth_memory = VK_NULL_HANDLE; }
    g_vk.depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

bool create_offscreen_color_target(uint32_t width, uint32_t height) {
    destroy_offscreen_color_target();
    if (width == 0 || height == 0) return false;
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_B8G8R8A8_UNORM;
    ici.extent = {width, height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g_vk.device, &ici, nullptr, &g_vk.offscreen_color) != VK_SUCCESS) return false;
    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(g_vk.device, g_vk.offscreen_color, &mr);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &g_vk.offscreen_color_mem) != VK_SUCCESS) return false;
    vkBindImageMemory(g_vk.device, g_vk.offscreen_color, g_vk.offscreen_color_mem, 0);

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = g_vk.offscreen_color;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_B8G8R8A8_UNORM;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(g_vk.device, &vci, nullptr, &g_vk.offscreen_color_view) != VK_SUCCESS) return false;
    g_vk.offscreen_color_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

void destroy_offscreen_color_target() {
    if (!g_vk.device) return;
    if (g_vk.offscreen_color_view) { vkDestroyImageView(g_vk.device, g_vk.offscreen_color_view, nullptr); g_vk.offscreen_color_view = VK_NULL_HANDLE; }
    if (g_vk.offscreen_color) { vkDestroyImage(g_vk.device, g_vk.offscreen_color, nullptr); g_vk.offscreen_color = VK_NULL_HANDLE; }
    if (g_vk.offscreen_color_mem) { vkFreeMemory(g_vk.device, g_vk.offscreen_color_mem, nullptr); g_vk.offscreen_color_mem = VK_NULL_HANDLE; }
    g_vk.offscreen_color_layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

bool create_white_fallback_texture() {
    const uint8_t white[4] = {255, 255, 255, 255};
    upload_rgba_mips_to_texture(g_vk.white_tex, 1, 1, white, sizeof(white), 1);
    return g_vk.white_tex.view != VK_NULL_HANDLE;
}

void destroy_white_fallback_texture() {
    if (!g_vk.device) return;
    if (g_vk.white_tex.view) { vkDestroyImageView(g_vk.device, g_vk.white_tex.view, nullptr); g_vk.white_tex.view = VK_NULL_HANDLE; }
    if (g_vk.white_tex.image) { vkDestroyImage(g_vk.device, g_vk.white_tex.image, nullptr); g_vk.white_tex.image = VK_NULL_HANDLE; }
    if (g_vk.white_tex.memory) { vkFreeMemory(g_vk.device, g_vk.white_tex.memory, nullptr); g_vk.white_tex.memory = VK_NULL_HANDLE; }
}

VkSampler get_or_create_sampler(VulkanTexture& tex) {
    const int aniso = std::clamp(g_vk.max_anisotropy, 1, 16);
    if (tex.cached_sampler != VK_NULL_HANDLE && tex.cached_aniso == aniso) {
        return tex.cached_sampler;
    }

    SamplerKey key{};
    key.wrap_s = tex.wrap_s;
    key.wrap_t = tex.wrap_t;
    key.min_filter = tex.min_filter;
    key.mag_filter = tex.mag_filter;
    key.max_aniso = static_cast<uint32_t>(aniso);

    auto it = g_vk.samplers.find(key);
    if (it != g_vk.samplers.end()) {
        tex.cached_sampler = it->second;
        tex.cached_aniso = aniso;
        return it->second;
    }

    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = (tex.mag_filter == 0x2600) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    sci.minFilter = (tex.min_filter == 0x2600 || tex.min_filter == 0x2700 || tex.min_filter == 0x2702)
        ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    sci.mipmapMode = (tex.min_filter == 0x2700 || tex.min_filter == 0x2701)
        ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = gl_wrap_to_vk(tex.wrap_s);
    sci.addressModeV = gl_wrap_to_vk(tex.wrap_t);
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.anisotropyEnable = (key.max_aniso > 1) ? VK_TRUE : VK_FALSE;
    sci.maxAnisotropy = static_cast<float>(key.max_aniso);
    sci.maxLod = VK_LOD_CLAMP_NONE;

    VkSampler sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(g_vk.device, &sci, nullptr, &sampler) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    g_vk.samplers[key] = sampler;
    tex.cached_sampler = sampler;
    tex.cached_aniso = aniso;
    return sampler;
}

static VulkanTexture* ensure_texture_slot(uint32_t tex_id) {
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

VulkanTexture* get_or_ready_texture(uint32_t tex_id) {
    if (tex_id == 0) return &g_vk.white_tex;
    VulkanTexture* tex = nullptr;
    if (tex_id < g_vk.tex_ptrs.size()) {
        tex = g_vk.tex_ptrs[tex_id];
    } else if (tex_id >= kDenseIdLimit) {
        auto it = g_vk.textures.find(tex_id);
        if (it != g_vk.textures.end()) tex = it->second.get();
    }
    if (!tex) return &g_vk.white_tex;
    if (tex->pending_job) {
        auto job = std::move(tex->pending_job);
        if (!job->done()) {
            lcs::graphics::TexturePipeline::instance().complete(*job);
        }
        if (job->ok && job->rgba && !job->rgba->empty()) {
            upload_rgba_mips_to_texture(*tex, job->width, job->height,
                                        job->rgba->data(), job->rgba->size(),
                                        std::max<uint32_t>(1u, job->mip_levels));
        }
    }
    return (tex->view != VK_NULL_HANDLE) ? tex : &g_vk.white_tex;
}

CachedGpuBuffer* get_or_upload_cached_buffer(uint32_t buf_id, uint64_t version,
                                             const uint8_t* data, size_t size) {
    if (!g_vk.initialized || !g_vk.device || buf_id == 0 || !data || size == 0) return nullptr;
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

    // If existing buffer is large enough and not in-flight hazard (or recreated on mutation),
    // allocate a fresh buffer on mutation to avoid GPU/CPU race on in-flight draws.
    if (cb->buffer != VK_NULL_HANDLE) {
        if (cb->mapped) {
            vkUnmapMemory(g_vk.device, cb->memory);
            cb->mapped = nullptr;
        }
        DeferredDestroy d{};
        d.retire_frame = g_vk.total_frames + kFramesInFlight + 1;
        d.buffer = cb->buffer;
        d.memory = cb->memory;
        g_vk.deferred_destroys.push_back(d);
        cb->buffer = VK_NULL_HANDLE;
        cb->memory = VK_NULL_HANDLE;
        cb->size = 0;
    }

    const size_t alloc_sz = (size + 255u) & ~size_t(255u);
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = alloc_sz;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g_vk.device, &bci, nullptr, &cb->buffer) != VK_SUCCESS) {
        return nullptr;
    }
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(g_vk.device, cb->buffer, &mr);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    // Prefer DEVICE_LOCAL + HOST_VISIBLE (ReBAR / unified APU memory like AMD Barcelo!)
    uint32_t mem_idx = UINT32_MAX;
    const VkMemoryPropertyFlags ideal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < g_vk.mem_props.memoryTypeCount; ++i) {
        if ((mr.memoryTypeBits & (1u << i)) &&
            (g_vk.mem_props.memoryTypes[i].propertyFlags & ideal) == ideal) {
            mem_idx = i;
            break;
        }
    }
    if (mem_idx == UINT32_MAX) {
        mem_idx = find_memory_type(mr.memoryTypeBits,
                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    mai.memoryTypeIndex = mem_idx;
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &cb->memory) != VK_SUCCESS) {
        vkDestroyBuffer(g_vk.device, cb->buffer, nullptr);
        cb->buffer = VK_NULL_HANDLE;
        return nullptr;
    }
    vkBindBufferMemory(g_vk.device, cb->buffer, cb->memory, 0);
    void* mapped = nullptr;
    if (vkMapMemory(g_vk.device, cb->memory, 0, alloc_sz, 0, &mapped) != VK_SUCCESS) {
        vkDestroyBuffer(g_vk.device, cb->buffer, nullptr);
        vkFreeMemory(g_vk.device, cb->memory, nullptr);
        cb->buffer = VK_NULL_HANDLE;
        cb->memory = VK_NULL_HANDLE;
        return nullptr;
    }
    cb->mapped = static_cast<uint8_t*>(mapped);
    std::memcpy(cb->mapped, data, size);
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
    CachedGpuBuffer* cb = it->second.get();
    if (cb->buffer || cb->memory) {
        if (cb->mapped) {
            vkUnmapMemory(g_vk.device, cb->memory);
            cb->mapped = nullptr;
        }
        DeferredDestroy d{};
        d.retire_frame = g_vk.total_frames + kFramesInFlight + 1;
        d.buffer = cb->buffer;
        d.memory = cb->memory;
        g_vk.deferred_destroys.push_back(d);
    }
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
        if (!ptr->image || !ptr->is_depth || ptr->width != width || ptr->height != height) {
            retire_texture_gpu_handles(*ptr);
            VkImageCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = VK_FORMAT_D32_SFLOAT;
            ici.extent = {width, height, 1};
            ici.mipLevels = 1;
            ici.arrayLayers = 1;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (vkCreateImage(g_vk.device, &ici, nullptr, &ptr->image) != VK_SUCCESS) return;
            VkMemoryRequirements mr{};
            vkGetImageMemoryRequirements(g_vk.device, ptr->image, &mr);
            VkMemoryAllocateInfo mai{};
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.allocationSize = mr.size;
            mai.memoryTypeIndex = find_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (vkAllocateMemory(g_vk.device, &mai, nullptr, &ptr->memory) != VK_SUCCESS) {
                vkDestroyImage(g_vk.device, ptr->image, nullptr);
                ptr->image = VK_NULL_HANDLE;
                return;
            }
            vkBindImageMemory(g_vk.device, ptr->image, ptr->memory, 0);
            VkImageViewCreateInfo vci{};
            vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            vci.image = ptr->image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = VK_FORMAT_D32_SFLOAT;
            vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vci.subresourceRange.levelCount = 1;
            vci.subresourceRange.layerCount = 1;
            if (vkCreateImageView(g_vk.device, &vci, nullptr, &ptr->view) != VK_SUCCESS) {
                vkDestroyImage(g_vk.device, ptr->image, nullptr);
                vkFreeMemory(g_vk.device, ptr->memory, nullptr);
                ptr->image = VK_NULL_HANDLE;
                ptr->memory = VK_NULL_HANDLE;
                return;
            }
            ptr->width = width;
            ptr->height = height;
            ptr->mip_levels = 1;
            ptr->format = VK_FORMAT_D32_SFLOAT;
            ptr->layout = VK_IMAGE_LAYOUT_UNDEFINED;
            ptr->is_depth = true;
            ptr->cached_sampler = VK_NULL_HANDLE;

            if (g_vk.frame_active) {
                end_rendering_if_active();
                transition_image_layout(g_vk.frames[g_vk.frame_idx].cmd, ptr->image,
                                        VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1);
            } else {
                VkCommandPool tmp_pool = VK_NULL_HANDLE;
                VkCommandBuffer cmd = begin_one_shot_cmd(tmp_pool);
                transition_image_layout(cmd, ptr->image, VK_IMAGE_ASPECT_DEPTH_BIT,
                                        VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1);
                end_one_shot_cmd(tmp_pool, cmd);
            }
            ptr->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        return;
    }

    ptr->is_depth = false;
    std::vector<uint8_t> rgba;
    convert_gl_pixels_to_rgba8(width, height, format, type, pixels, rgba);
    uint32_t mips = 1;
    if (want_mips && pixels && width > 1 && height > 1) {
        mips = lcs::graphics::build_mip_chain(rgba, width, height);
    }
    upload_rgba_mips_to_texture(*ptr, width, height, rgba.data(), rgba.size(), mips);
}

void upload_vulkan_texture_rgba8(uint32_t tex_id, uint32_t width, uint32_t height,
                                 std::vector<uint8_t>&& rgba_pixels, uint32_t mip_levels) {
    if (!g_vk.initialized || tex_id == 0 || width == 0 || height == 0) return;
    VulkanTexture* ptr = ensure_texture_slot(tex_id);
    ptr->pending_job.reset();
    upload_rgba_mips_to_texture(*ptr, width, height, rgba_pixels.data(), rgba_pixels.size(),
                                std::max<uint32_t>(1u, mip_levels));
}

void update_vulkan_texture_sub(uint32_t tex_id, int32_t xoffset, int32_t yoffset,
                               uint32_t width, uint32_t height,
                               uint32_t format, uint32_t type, const void* pixels) {
    if (!g_vk.initialized || tex_id == 0 || width == 0 || height == 0 || !pixels) return;
    auto it = g_vk.textures.find(tex_id);
    if (it == g_vk.textures.end() || !it->second->image) return;
    VulkanTexture& tex = *it->second;
    if (xoffset < 0 || yoffset < 0 ||
        static_cast<uint32_t>(xoffset) + width > tex.width ||
        static_cast<uint32_t>(yoffset) + height > tex.height) {
        return;
    }
    std::vector<uint8_t> rgba;
    convert_gl_pixels_to_rgba8(width, height, format, type, pixels, rgba);

    bool use_frame_cmd = g_vk.frame_active;
    VkCommandPool tmp_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkBuffer staging_buf = VK_NULL_HANDLE;
    VkDeviceMemory staging_mem = VK_NULL_HANDLE;
    VkDeviceSize staging_off = 0;

    if (use_frame_cmd) {
        end_rendering_if_active();
        VulkanUploadSlice slice = alloc_upload_slice(g_vk.frames[g_vk.frame_idx], rgba.size(), 16);
        if (slice.cpu_ptr) {
            std::memcpy(slice.cpu_ptr, rgba.data(), rgba.size());
            staging_buf = slice.buffer;
            staging_off = slice.offset;
            cmd = g_vk.frames[g_vk.frame_idx].cmd;
        } else {
            use_frame_cmd = false;
        }
    }
    if (!use_frame_cmd) {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = rgba.size();
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkCreateBuffer(g_vk.device, &bci, nullptr, &staging_buf) != VK_SUCCESS) return;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(g_vk.device, staging_buf, &mr);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_memory_type(
            mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(g_vk.device, &mai, nullptr, &staging_mem) != VK_SUCCESS) {
            vkDestroyBuffer(g_vk.device, staging_buf, nullptr);
            return;
        }
        vkBindBufferMemory(g_vk.device, staging_buf, staging_mem, 0);
        void* mapped = nullptr;
        vkMapMemory(g_vk.device, staging_mem, 0, rgba.size(), 0, &mapped);
        std::memcpy(mapped, rgba.data(), rgba.size());
        vkUnmapMemory(g_vk.device, staging_mem);
        cmd = begin_one_shot_cmd(tmp_pool);
    }

    transition_image_layout(cmd, tex.image, VK_IMAGE_ASPECT_COLOR_BIT,
                            tex.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tex.mip_levels);
    VkBufferImageCopy reg{};
    reg.bufferOffset = staging_off;
    reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    reg.imageSubresource.mipLevel = 0;
    reg.imageSubresource.layerCount = 1;
    reg.imageOffset = {xoffset, yoffset, 0};
    reg.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(cmd, staging_buf, tex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
    transition_image_layout(cmd, tex.image, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, tex.mip_levels);
    tex.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    if (!use_frame_cmd) {
        end_one_shot_cmd(tmp_pool, cmd);
        vkDestroyBuffer(g_vk.device, staging_buf, nullptr);
        vkFreeMemory(g_vk.device, staging_mem, nullptr);
    }
}

void upload_vulkan_texture_async(uint32_t tex_id, std::shared_ptr<lcs::graphics::TextureJob> job) {
    if (!g_vk.initialized || tex_id == 0 || !job) return;
    VulkanTexture* ptr = ensure_texture_slot(tex_id);
    ptr->pending_job = std::move(job);
}

void set_vulkan_texture_param(uint32_t tex_id, uint32_t pname, int32_t param) {
    if (!g_vk.initialized || tex_id == 0) return;
    VulkanTexture* ptr = ensure_texture_slot(tex_id);
    switch (pname) {
        case 0x2800: ptr->mag_filter = static_cast<uint32_t>(param); ptr->cached_sampler = VK_NULL_HANDLE; break;
        case 0x2801: ptr->min_filter = static_cast<uint32_t>(param); ptr->cached_sampler = VK_NULL_HANDLE; break;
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
    retire_texture_gpu_handles(*it->second);
    g_vk.textures.erase(it);
}

void flush_deferred_destroys(uint64_t completed_frame) {
    if (!g_vk.device) return;
    while (!g_vk.deferred_destroys.empty() && g_vk.deferred_destroys.front().retire_frame <= completed_frame) {
        const DeferredDestroy& d = g_vk.deferred_destroys.front();
        if (d.view) vkDestroyImageView(g_vk.device, d.view, nullptr);
        if (d.image) vkDestroyImage(g_vk.device, d.image, nullptr);
        if (d.buffer) vkDestroyBuffer(g_vk.device, d.buffer, nullptr);
        if (d.memory) vkFreeMemory(g_vk.device, d.memory, nullptr);
        g_vk.deferred_destroys.pop_front();
    }
}

void destroy_all_resources() {
    if (!g_vk.device) return;
    for (auto& [id, cb] : g_vk.gpu_buffers) {
        if (cb->mapped) { vkUnmapMemory(g_vk.device, cb->memory); cb->mapped = nullptr; }
        if (cb->buffer) vkDestroyBuffer(g_vk.device, cb->buffer, nullptr);
        if (cb->memory) vkFreeMemory(g_vk.device, cb->memory, nullptr);
    }
    g_vk.gpu_buffers.clear();
    g_vk.buf_ptrs.clear();
    for (auto& [id, tex] : g_vk.textures) {
        if (tex->view) vkDestroyImageView(g_vk.device, tex->view, nullptr);
        if (tex->image) vkDestroyImage(g_vk.device, tex->image, nullptr);
        if (tex->memory) vkFreeMemory(g_vk.device, tex->memory, nullptr);
    }
    g_vk.textures.clear();
    g_vk.tex_ptrs.clear();
    flush_deferred_destroys(UINT64_MAX);
    for (auto& [k, smp] : g_vk.samplers) {
        if (smp) vkDestroySampler(g_vk.device, smp, nullptr);
    }
    g_vk.samplers.clear();
    destroy_white_fallback_texture();
    destroy_depth_target();
    destroy_offscreen_color_target();
}

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
