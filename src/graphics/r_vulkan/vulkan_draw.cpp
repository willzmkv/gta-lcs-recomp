#if defined(LCS_ENABLE_VULKAN)

// The game's draws. Buffers that stay the same live in video memory and are bound as they are; the rest
// goes through the frame's upload chunks.

#include "vulkan_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace lcs::graphics::vulkan {

namespace {

constexpr uint32_t kGlByte = 0x1400;
constexpr uint32_t kGlUnsignedByte = 0x1401;
constexpr uint32_t kGlShort = 0x1402;
constexpr uint32_t kGlUnsignedShort = 0x1403;
constexpr uint32_t kGlInt = 0x1404;
constexpr uint32_t kGlUnsignedInt = 0x1405;
constexpr uint32_t kGlFloat = 0x1406;
constexpr uint32_t kGlHalfFloat = 0x140B;
constexpr uint32_t kGlHalfFloatOes = 0x8D61;
constexpr uint32_t kGlFixed = 0x140C;

constexpr uint32_t kGlPoints = 0x0000;
constexpr uint32_t kGlLines = 0x0001;
constexpr uint32_t kGlLineLoop = 0x0002;
constexpr uint32_t kGlLineStrip = 0x0003;
constexpr uint32_t kGlTriangles = 0x0004;
constexpr uint32_t kGlTriangleStrip = 0x0005;
constexpr uint32_t kGlTriangleFan = 0x0006;

size_t gl_type_size(uint32_t type) {
    switch (type) {
        case kGlByte:
        case kGlUnsignedByte:  return 1;
        case kGlShort:
        case kGlUnsignedShort:
        case kGlHalfFloat:
        case kGlHalfFloatOes:  return 2;
        case kGlInt:
        case kGlUnsignedInt:
        case kGlFloat:
        case kGlFixed:         return 4;
        default:               return 4;
    }
}

// Map GL vertex attribute format directly to a mandatory Vulkan 1.0 VkFormat.
// Sets out_sint or out_uint when integer SINT/UINT format is used (requiring VS int/uint input variant).
VkFormat gl_attr_to_vk_format(uint32_t size, uint32_t type, bool normalized, bool& out_sint, bool& out_uint) {
    out_sint = false;
    out_uint = false;
    if (type == kGlFloat) {
        switch (size) {
            case 1: return VK_FORMAT_R32_SFLOAT;
            case 2: return VK_FORMAT_R32G32_SFLOAT;
            case 3: return VK_FORMAT_R32G32B32_SFLOAT;
            case 4: return VK_FORMAT_R32G32B32A32_SFLOAT;
            default: return VK_FORMAT_UNDEFINED;
        }
    }
    if (type == kGlHalfFloat || type == kGlHalfFloatOes) {
        if (size == 2) return VK_FORMAT_R16G16_SFLOAT;
        if (size == 4) return VK_FORMAT_R16G16B16A16_SFLOAT;
        return VK_FORMAT_UNDEFINED;
    }
    if (type == kGlUnsignedByte) {
        if (normalized) {
            if (size == 4) return VK_FORMAT_R8G8B8A8_UNORM;
            if (size == 2) return VK_FORMAT_R8G8_UNORM;
            if (size == 1) return VK_FORMAT_R8_UNORM;
            return VK_FORMAT_UNDEFINED;
        }
        out_uint = true;
        if (size == 4) return VK_FORMAT_R8G8B8A8_UINT;
        if (size == 2) return VK_FORMAT_R8G8_UINT;
        if (size == 1) return VK_FORMAT_R8_UINT;
        return VK_FORMAT_UNDEFINED;
    }
    if (type == kGlByte) {
        if (normalized) {
            if (size == 4) return VK_FORMAT_R8G8B8A8_SNORM;
            if (size == 2) return VK_FORMAT_R8G8_SNORM;
            if (size == 1) return VK_FORMAT_R8_SNORM;
            return VK_FORMAT_UNDEFINED;
        }
        out_sint = true;
        if (size == 4) return VK_FORMAT_R8G8B8A8_SINT;
        if (size == 2) return VK_FORMAT_R8G8_SINT;
        if (size == 1) return VK_FORMAT_R8_SINT;
        return VK_FORMAT_UNDEFINED;
    }
    if (type == kGlShort) {
        if (normalized) {
            if (size == 4) return VK_FORMAT_R16G16B16A16_SNORM;
            if (size == 2) return VK_FORMAT_R16G16_SNORM;
            if (size == 1) return VK_FORMAT_R16_SNORM;
            return VK_FORMAT_UNDEFINED;
        }
        out_sint = true;
        if (size == 4) return VK_FORMAT_R16G16B16A16_SINT;
        if (size == 2) return VK_FORMAT_R16G16_SINT;
        if (size == 1) return VK_FORMAT_R16_SINT;
        return VK_FORMAT_UNDEFINED;
    }
    if (type == kGlUnsignedShort) {
        if (normalized) {
            if (size == 4) return VK_FORMAT_R16G16B16A16_UNORM;
            if (size == 2) return VK_FORMAT_R16G16_UNORM;
            if (size == 1) return VK_FORMAT_R16_UNORM;
            return VK_FORMAT_UNDEFINED;
        }
        out_uint = true;
        if (size == 4) return VK_FORMAT_R16G16B16A16_UINT;
        if (size == 2) return VK_FORMAT_R16G16_UINT;
        if (size == 1) return VK_FORMAT_R16_UINT;
        return VK_FORMAT_UNDEFINED;
    }
    return VK_FORMAT_UNDEFINED;
}

inline VulkanProgram* lookup_program_fast(uint32_t prog_id) {
    if (prog_id < g_vk.prog_ptrs.size()) {
        return g_vk.prog_ptrs[prog_id];
    }
    auto it = g_vk.programs.find(prog_id);
    return (it != g_vk.programs.end()) ? &it->second : nullptr;
}

inline void read_attr_float4(const uint8_t* ptr, int32_t size, uint32_t type, bool normalized, float out[4]) {
    out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
    const int n = std::clamp<int>(size, 1, 4);
    if (type == kGlFloat) {
        const auto* f = reinterpret_cast<const float*>(ptr);
        for (int i = 0; i < n; ++i) out[i] = f[i];
    } else if (type == kGlUnsignedByte) {
        const float s = normalized ? (1.0f / 255.0f) : 1.0f;
        for (int i = 0; i < n; ++i) out[i] = static_cast<float>(ptr[i]) * s;
    } else if (type == kGlByte) {
        const auto* b = reinterpret_cast<const int8_t*>(ptr);
        const float s = normalized ? (1.0f / 127.0f) : 1.0f;
        for (int i = 0; i < n; ++i) out[i] = std::max(-1.0f, static_cast<float>(b[i]) * s);
    } else if (type == kGlShort) {
        const auto* v = reinterpret_cast<const int16_t*>(ptr);
        const float s = normalized ? (1.0f / 32767.0f) : 1.0f;
        for (int i = 0; i < n; ++i) out[i] = std::max(-1.0f, static_cast<float>(v[i]) * s);
    } else if (type == kGlUnsignedShort) {
        const auto* v = reinterpret_cast<const uint16_t*>(ptr);
        const float s = normalized ? (1.0f / 65535.0f) : 1.0f;
        for (int i = 0; i < n; ++i) out[i] = static_cast<float>(v[i]) * s;
    } else if (type == kGlFixed) {
        const auto* v = reinterpret_cast<const int32_t*>(ptr);
        for (int i = 0; i < n; ++i) out[i] = static_cast<float>(v[i]) / 65536.0f;
    } else if (type == kGlInt) {
        const auto* v = reinterpret_cast<const int32_t*>(ptr);
        for (int i = 0; i < n; ++i) out[i] = static_cast<float>(v[i]);
    } else if (type == kGlUnsignedInt) {
        const auto* v = reinterpret_cast<const uint32_t*>(ptr);
        for (int i = 0; i < n; ++i) out[i] = static_cast<float>(v[i]);
    }
}

constexpr uint32_t kDescriptorSetsPerPool = 1024;

VkDescriptorPool create_descriptor_pool() {
    const VkDescriptorPoolSize sizes[4]{
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kDescriptorSetsPerPool},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kDescriptorSetsPerPool},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kDescriptorSetsPerPool * kMaxSamplers},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kDescriptorSetsPerPool * kMaxSamplers},
    };
    VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    ci.maxSets = kDescriptorSetsPerPool;
    ci.poolSizeCount = 4;
    ci.pPoolSizes = sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vk_check(vkCreateDescriptorPool(g_vk.device, &ci, nullptr, &pool), "vkCreateDescriptorPool");
    return pool;
}

// A set from the frame's pools: a full pool is followed by the next one, created when there is none.
VkDescriptorSet alloc_descriptor_set(FrameContext& f) {
    for (;;) {
        const bool fresh = f.desc_pool_idx == f.desc_pools.size();
        if (fresh) {
            const VkDescriptorPool pool = create_descriptor_pool();
            if (!pool) return VK_NULL_HANDLE;
            f.desc_pools.push_back(pool);
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = f.desc_pools[f.desc_pool_idx];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &g_vk.desc_set_layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        const VkResult result = vkAllocateDescriptorSets(g_vk.device, &ai, &set);
        if (result == VK_SUCCESS) return set;
        if (fresh || (result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL)) {
            vk_check(result, "vkAllocateDescriptorSets");
            return VK_NULL_HANDLE;
        }
        ++f.desc_pool_idx;
    }
}

bool is_attachment_of_bound_fbo(const VulkanTexture& tex) {
    return g_vk.bound_fbo != 0 && tex.id != 0 &&
           (tex.id == g_vk.bound_fbo_color_tex || tex.id == g_vk.bound_fbo_depth_tex);
}

struct DrawTextures {
    VulkanTexture* textures[kMaxSamplers];
    VkSampler samplers[kMaxSamplers];
    uint8_t sto_mask = 0;
};

void resolve_textures(const uint32_t ids[8], DrawTextures& out) {
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        VulkanTexture* tex = ids[i] ? get_or_ready_texture(ids[i]) : &g_vk.white_tex;
        if (tex->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && tex != &g_vk.white_tex) {
            if (is_attachment_of_bound_fbo(*tex)) {
                tex = &g_vk.white_tex; // a pass cannot read what it is drawing to
            } else {
                end_rendering_if_active();
                transition_texture(g_vk.frames[g_vk.frame_idx].cmd, *tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
        }
        out.textures[i] = tex;
        out.samplers[i] = get_or_create_sampler(*tex);
    }
    if (g_vk.stochastic_mode > 0) {
        if (out.textures[0]->stochastic) out.sto_mask |= 1u;
        if (out.textures[1]->stochastic) out.sto_mask |= 2u;
        if (out.sto_mask && g_vk.stochastic_mode >= 2) out.sto_mask |= 4u;
    }
}

// The draw's uniforms, padded with zeros up to the size the shader declares.
VulkanUploadSlice upload_uniforms(FrameContext& f, const VulkanProgram& prog, const uint8_t* data, uint32_t bytes) {
    const uint32_t range = std::max(prog.cbuffer_size, bytes);
    const VulkanUploadSlice slice = alloc_upload_slice(f, range, uniform_alignment());
    if (!slice.cpu_ptr) return slice;
    if (!data) bytes = 0;
    if (bytes > 0) std::memcpy(slice.cpu_ptr, data, bytes);
    if (range > bytes) std::memset(slice.cpu_ptr + bytes, 0, range - bytes);
    return slice;
}

VkRect2D scale_rect(const VkRect2D& r, float sx, float sy) {
    if (sx == 1.0f && sy == 1.0f) return r;
    const auto x0 = static_cast<int32_t>(std::floor(static_cast<float>(r.offset.x) * sx));
    const auto y0 = static_cast<int32_t>(std::floor(static_cast<float>(r.offset.y) * sy));
    const float right = static_cast<float>(int64_t{r.offset.x} + r.extent.width) * sx;
    const float bottom = static_cast<float>(int64_t{r.offset.y} + r.extent.height) * sy;
    return {{x0, y0}, {static_cast<uint32_t>(std::max(0.0f, std::ceil(right) - static_cast<float>(x0))),
                       static_cast<uint32_t>(std::max(0.0f, std::ceil(bottom) - static_cast<float>(y0)))}};
}

// Where the game draws in the target, without the upscaler's sub-pixel offset: left, top, width, height.
std::array<float, 4> scaled_viewport() {
    const ActiveTargets& t = g_vk.active;
    const VkViewport& vp = g_vk.viewport;
    return {vp.x * t.scale_x, vp.y * t.scale_y,
            vp.width > 0.0f ? vp.width * t.scale_x : static_cast<float>(t.extent.width),
            vp.height > 0.0f ? vp.height * t.scale_y : static_cast<float>(t.extent.height)};
}

VkRect2D clip_scissor(const VkRect2D& rect, const VkExtent2D& target) {
    const int64_t x0 = std::clamp<int64_t>(rect.offset.x, 0, target.width);
    const int64_t y0 = std::clamp<int64_t>(rect.offset.y, 0, target.height);
    const int64_t x1 = std::clamp<int64_t>(int64_t{rect.offset.x} + rect.extent.width, x0, target.width);
    const int64_t y1 = std::clamp<int64_t>(int64_t{rect.offset.y} + rect.extent.height, y0, target.height);
    return {{static_cast<int32_t>(x0), static_cast<int32_t>(y0)},
            {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
}

void set_depth_bias(VkCommandBuffer cmd, float constant, float clamp, float slope) {
    if (g_vk.bound_depth_bias_valid && g_vk.bound_depth_bias_const == constant &&
        g_vk.bound_depth_bias_clamp == clamp && g_vk.bound_depth_bias_slope == slope) {
        return;
    }
    vkCmdSetDepthBias(cmd, constant, clamp, slope);
    g_vk.bound_depth_bias_valid = true;
    g_vk.bound_depth_bias_const = constant;
    g_vk.bound_depth_bias_clamp = clamp;
    g_vk.bound_depth_bias_slope = slope;
}

void set_dynamic_state(VkCommandBuffer cmd, const VulkanRenderState& state) {
    const VkExtent2D target = g_vk.active.extent;
    if (g_vk.viewport_dirty) {
        VkViewport vp = g_vk.viewport;
        const std::array<float, 4> at = scaled_viewport();
        // (less than half a pixel: the centres of the pixels at the edges stay inside)
        vp.x = at[0] + g_vk.active.jitter.x;
        vp.y = at[1] + g_vk.active.jitter.y;
        vp.width = at[2];
        vp.height = at[3];
        vp.minDepth = std::clamp(vp.minDepth, 0.0f, 1.0f);
        vp.maxDepth = std::clamp(vp.maxDepth, 0.0f, 1.0f);
        // Negative height: the clip space of the shaders has Y up, as in Direct3D and OpenGL.
        vp.y += vp.height;
        vp.height = -vp.height;
        vkCmdSetViewport(cmd, 0, 1, &vp);
        g_vk.viewport_dirty = false;
    }
    const VkRect2D scissor = (state.scissor_enabled && g_vk.scissor_set)
        ? clip_scissor(scale_rect(g_vk.scissor, g_vk.active.scale_x, g_vk.active.scale_y), target) : VkRect2D{{0, 0}, target};
    if (g_vk.scissor_dirty || std::memcmp(&scissor, &g_vk.bound_scissor, sizeof(scissor)) != 0) {
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        g_vk.bound_scissor = scissor;
        g_vk.scissor_dirty = false;
    }
    if (g_vk.bound_stencil_ref != state.stencil_ref) {
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, state.stencil_ref);
        g_vk.bound_stencil_ref = state.stencil_ref;
    }
    if (g_vk.active.color_format == VK_FORMAT_UNDEFINED) {
        // The shadow map's bias, as in the Direct3D 12 backend
        set_depth_bias(cmd, 150.0f, g_vk.has_depth_bias_clamp ? 0.01f : 0.0f, 1.5f);
    } else if (state.polygon_offset_fill) {
        const float units = std::isfinite(state.polygon_offset_units) ? state.polygon_offset_units : 0.0f;
        const float factor = std::isfinite(state.polygon_offset_factor) ? state.polygon_offset_factor : 0.0f;
        set_depth_bias(cmd, std::clamp(std::round(units), -100000.0f, 100000.0f), 0.0f, factor);
    }
}

// Binds everything but the vertices. False when the draw cannot happen (no target, no pipeline).
bool bind_draw(FrameContext& f, VulkanProgram& prog, const VulkanRenderState& state, VkPrimitiveTopology topology,
               const DrawTextures& tex, const VulkanUploadSlice& uniforms, const NativeVertexInputDesc& vertex_input,
               uint32_t sint_mask, uint32_t uint_mask, uint64_t state_seq) {
    const VkDescriptorSet set = get_or_alloc_desc_set(f, tex.textures, tex.samplers, uniforms.buffer,
                                                      static_cast<uint32_t>(uniforms.size), tex.sto_mask);
    if (!set) return false;
    ensure_rendering_begun();
    if (!g_vk.rendering_active) return false;
    const VkPipeline pipeline = get_or_create_pipeline(prog, state, topology, g_vk.active.color_format,
                                                       g_vk.active.depth_format, vertex_input,
                                                       sint_mask, uint_mask, state_seq, g_vk.active.samples);
    if (!pipeline) return false;
    if (g_vk.bound_pipeline != pipeline) {
        vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        g_vk.bound_pipeline = pipeline;
    }
    const uint32_t offset = static_cast<uint32_t>(uniforms.offset);
    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeline_layout, 0, 1, &set, 1, &offset);
    set_dynamic_state(f.cmd, state);
    ++g_vk.total_draws;
    return true;
}

bool draw_target_exists() {
    return g_vk.bound_fbo == 0 || g_vk.bound_fbo_color_tex != 0 || g_vk.bound_fbo_depth_tex != 0;
}

template <typename Index>
void read_indices(const void* src, uint32_t count, std::vector<uint32_t>& out) {
    out.resize(count);
    const auto* p = static_cast<const uint8_t*>(src);
    for (uint32_t i = 0; i < count; ++i) {
        Index v;
        std::memcpy(&v, p + i * sizeof(Index), sizeof(Index));
        out[i] = v;
    }
}

} // namespace

uint64_t DescSetCache::hash(const DescSetKey& key) {
    uint64_t words[sizeof(DescSetKey) / 8];
    std::memcpy(words, &key, sizeof(key));
    uint64_t h = 0x9E3779B97F4A7C15ULL;
    for (const uint64_t w : words) {
        h = (h ^ w) * 0xBF58476D1CE4E5B9ULL;
        h ^= h >> 29;
    }
    return h;
}

VkDescriptorSet DescSetCache::find(const DescSetKey& key, uint64_t h) const {
    if (m_slots.empty()) return VK_NULL_HANDLE;
    for (size_t i = h & (kCapacity - 1);; i = (i + 1) & (kCapacity - 1)) {
        const Slot& slot = m_slots[i];
        if (!slot.set) return VK_NULL_HANDLE;
        if (slot.hash == h && std::memcmp(&m_keys[slot.key], &key, sizeof(key)) == 0) return slot.set;
    }
}

void DescSetCache::insert(const DescSetKey& key, uint64_t h, VkDescriptorSet set) {
    if (m_slots.empty()) m_slots.resize(kCapacity);
    if (m_keys.size() + 1 >= kCapacity) return; // a huge frame: the set is used once and not remembered
    size_t i = h & (kCapacity - 1);
    while (m_slots[i].set) i = (i + 1) & (kCapacity - 1);
    m_slots[i] = {h, set, static_cast<uint32_t>(m_keys.size())};
    m_keys.push_back(key);
}

void DescSetCache::clear() {
    std::fill(m_slots.begin(), m_slots.end(), Slot{});
    m_keys.clear();
}

size_t uniform_alignment() {
    return std::max<size_t>(16, static_cast<size_t>(g_vk.device_props.limits.minUniformBufferOffsetAlignment));
}

VkDescriptorSet get_or_alloc_desc_set(FrameContext& f, VulkanTexture* const textures[kMaxSamplers],
                                      const VkSampler samplers[kMaxSamplers],
                                      VkBuffer ubo0_buffer, uint32_t ubo0_range, uint8_t sto_mask) {
    DescSetKey key{};
    key.ubo0_buffer = ubo0_buffer;
    key.ubo0_range = ubo0_range;
    key.sto_mask = sto_mask & 7u;
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        key.views[i] = textures[i]->view_serial;
        key.samplers[i] = samplers[i];
    }
    if (f.last_desc_valid && std::memcmp(&key, &f.last_desc_key, sizeof(key)) == 0) return f.last_desc_set;

    const uint64_t hash = DescSetCache::hash(key);
    VkDescriptorSet set = f.desc_cache.find(key, hash);
    if (!set) {
        set = alloc_descriptor_set(f);
        if (!set) return VK_NULL_HANDLE;

        const VkDescriptorBufferInfo ubo0{ubo0_buffer, 0, ubo0_range};
        const VkDescriptorBufferInfo ubo1{f.color_grade_ubo_buffer, f.color_grade_ubo_offsets[key.sto_mask], 16};
        VkDescriptorImageInfo images[kMaxSamplers]{};
        VkDescriptorImageInfo smps[kMaxSamplers]{};
        VkWriteDescriptorSet writes[2 + 2 * kMaxSamplers]{};
        uint32_t n = 0;
        auto add = [&](uint32_t binding, VkDescriptorType type) -> VkWriteDescriptorSet& {
            VkWriteDescriptorSet& w = writes[n++];
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = set;
            w.dstBinding = binding;
            w.descriptorCount = 1;
            w.descriptorType = type;
            return w;
        };
        add(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC).pBufferInfo = &ubo0;
        add(1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER).pBufferInfo = &ubo1;
        for (uint32_t i = 0; i < kMaxSamplers; ++i) {
            images[i].imageView = textures[i]->view;
            images[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            smps[i].sampler = key.samplers[i];
            add(kTextureBindingBase + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).pImageInfo = &images[i];
            add(kSamplerBindingBase + i, VK_DESCRIPTOR_TYPE_SAMPLER).pImageInfo = &smps[i];
        }
        vkUpdateDescriptorSets(g_vk.device, n, writes, 0, nullptr);
        f.desc_cache.insert(key, hash, set);
    }
    f.last_desc_valid = true;
    f.last_desc_key = key;
    f.last_desc_set = set;
    return set;
}

// The slow path: unpacks the vertices to float4s. For client-side arrays, byte indices, triangle fans,
// line loops and vertex formats Vulkan does not have.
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
                 const VulkanVertexAttrDraw attribs[16]) {
    if (count == 0 || !ensure_frame_open() || !draw_target_exists()) return;
    VulkanProgram* prog_ptr = lookup_program_fast(prog_id);
    if (!prog_ptr || !prog_ptr->valid) return;
    VulkanProgram& prog = *prog_ptr;

    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    switch (gl_mode) {
        case kGlTriangles:
        case kGlTriangleFan:   topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
        case kGlTriangleStrip: topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
        case kGlLines:         topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
        case kGlLineLoop:
        case kGlLineStrip:     topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
        case kGlPoints:        topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
        default:               return;
    }

    std::vector<uint32_t>& indices = g_vk.scratch_indices;
    indices.clear();
    uint32_t min_vtx = first_vertex;
    uint32_t max_vtx = first_vertex + count - 1;
    if (indexed) {
        if (!index_ptr) return;
        const size_t index_bytes = gl_type_size(index_type);
        if (index_available_bytes > 0) {
            count = static_cast<uint32_t>(std::min<size_t>(count, index_available_bytes / index_bytes));
        }
        if (count == 0) return;
        switch (index_type) {
            case kGlUnsignedShort: read_indices<uint16_t>(index_ptr, count, indices); break;
            case kGlUnsignedInt:   read_indices<uint32_t>(index_ptr, count, indices); break;
            case kGlUnsignedByte:  read_indices<uint8_t>(index_ptr, count, indices); break;
            default:               return;
        }
        const auto [lo, hi] = std::minmax_element(indices.begin(), indices.end());
        min_vtx = *lo;
        max_vtx = *hi;
        for (uint32_t& index : indices) index -= min_vtx;
    }
    if (max_vtx < min_vtx || max_vtx - min_vtx >= 500000u) return;
    const uint32_t num_verts = max_vtx - min_vtx + 1;

    if (gl_mode == kGlTriangleFan) {
        if (count < 3) return;
        std::vector<uint32_t>& fan = g_vk.scratch_expanded;
        fan.clear();
        fan.reserve(static_cast<size_t>(count - 2) * 3);
        auto vertex = [&](uint32_t i) { return indexed ? indices[i] : i; };
        for (uint32_t i = 1; i + 1 < count; ++i) {
            fan.push_back(vertex(0));
            fan.push_back(vertex(i));
            fan.push_back(vertex(i + 1));
        }
        indices.swap(fan);
    } else if (gl_mode == kGlLineLoop && count > 2) {
        if (!indexed) {
            for (uint32_t i = 0; i < count; ++i) indices.push_back(i);
        }
        indices.push_back(indices.front());
    }

    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    DrawTextures tex;
    resolve_textures(bound_textures, tex);

    // One interleaved stream with a float4 per attribute
    const uint32_t num_attrs = static_cast<uint32_t>(prog.attribs.size());
    const uint32_t stride = std::max<uint32_t>(num_attrs * 16u, 16u);
    NativeVertexInputDesc vertex_input{};
    VulkanUploadSlice vertices{};
    if (num_attrs > 0) {
        vertices = alloc_upload_slice(f, static_cast<size_t>(num_verts) * stride, 16);
        if (!vertices.cpu_ptr) return;
        vertex_input.binding_count = 1;
        vertex_input.bindings[0] = {0, stride, VK_VERTEX_INPUT_RATE_VERTEX};
        vertex_input.layout_hash = 0x9E3779B97F4A7C15ULL ^ (static_cast<uint64_t>(prog.attrib_mask) << 16) ^ stride;
    }
    for (uint32_t ai = 0; ai < num_attrs; ++ai) {
        const int32_t loc = prog.attribs[ai].location;
        if (loc < 0 || loc >= 16) continue;
        if (vertex_input.attr_count < 16) {
            vertex_input.attrs[vertex_input.attr_count++] =
                {static_cast<uint32_t>(loc), 0, VK_FORMAT_R32G32B32A32_SFLOAT, ai * 16u};
        }
        const VulkanVertexAttrDraw& a = attribs[loc];
        const bool enabled = ((active_attrib_mask & (1u << loc)) != 0) && (a.base_ptr != nullptr);
        const size_t tightly = static_cast<size_t>(std::clamp(a.size, 1, 4)) * gl_type_size(a.type);
        const size_t src_stride = (a.stride > 0) ? static_cast<size_t>(a.stride) : tightly;
        const auto* base = static_cast<const uint8_t*>(a.base_ptr);
        for (uint32_t v = 0; v < num_verts; ++v) {
            float value[4];
            const size_t at = (static_cast<size_t>(min_vtx) + v) * src_stride;
            if (enabled && at + tightly <= a.available_bytes) {
                read_attr_float4(base + at, a.size, a.type, a.normalized, value);
            } else {
                std::memcpy(value, a.default_val, sizeof(value));
            }
            std::memcpy(vertices.cpu_ptr + static_cast<size_t>(v) * stride + ai * size_t{16}, value, sizeof(value));
        }
    }

    VulkanUploadSlice index_slice{};
    if (!indices.empty()) {
        index_slice = alloc_upload_slice(f, indices.size() * sizeof(uint32_t), 4);
        if (!index_slice.cpu_ptr) return;
        std::memcpy(index_slice.cpu_ptr, indices.data(), indices.size() * sizeof(uint32_t));
    }
    const VulkanUploadSlice uniforms = upload_uniforms(f, prog, uniform_data, uniform_size);
    if (!uniforms.cpu_ptr) return;
    if (!bind_draw(f, prog, state, topology, tex, uniforms, vertex_input, 0, 0, UINT64_MAX)) return;

    if (num_attrs > 0) {
        vkCmdBindVertexBuffers(f.cmd, 0, 1, &vertices.buffer, &vertices.offset);
        g_vk.bound_vb_count = 0;
    }
    if (!indices.empty()) {
        vkCmdBindIndexBuffer(f.cmd, index_slice.buffer, index_slice.offset, VK_INDEX_TYPE_UINT32);
        g_vk.bound_ebo = VK_NULL_HANDLE;
        vkCmdDrawIndexed(f.cmd, static_cast<uint32_t>(indices.size()), 1, 0, 0, 0);
    } else {
        vkCmdDraw(f.cmd, num_verts, 1, 0, 0);
    }
}

namespace {

struct FastVertexInput {
    NativeVertexInputDesc desc{};
    VkBuffer buffers[16]{};
    VkDeviceSize offsets[16]{};
    uint32_t sint_mask = 0;
    uint32_t uint_mask = 0;
};

// The buffer of a vertex or index buffer object: in video memory, or in this frame's upload chunk when the
// game keeps rewriting it (draws that share it upload it once).
bool resolve_buffer(FrameContext& f, uint32_t id, uint64_t version, uint32_t mutations,
                    const uint8_t* data, size_t size, VkBuffer& buffer, VkDeviceSize& base) {
    if (mutations <= 2) {
        const CachedGpuBuffer* cached = get_or_upload_cached_buffer(id, version, data, size);
        if (!cached) return false;
        buffer = cached->buffer;
        base = 0;
        return true;
    }
    DynBufSlice& slot = f.dyn_buf_cache[id];
    if (!slot.buffer || slot.version != version || slot.size < size) {
        const VulkanUploadSlice slice = alloc_upload_slice(f, size, 16);
        if (!slice.cpu_ptr) return false;
        std::memcpy(slice.cpu_ptr, data, size);
        slot = {version, slice.buffer, slice.offset, size};
    }
    buffer = slot.buffer;
    base = slot.base_offset;
    return true;
}

// Describes the game's vertex buffers as they are. False when Vulkan cannot read them directly.
bool build_fast_vertex_input(FrameContext& f, const VulkanProgram& prog, uint32_t active_mask,
                             const VulkanFastAttrRef attrs[16], uint32_t first_vertex, uint32_t count, bool indexed,
                             FastVertexInput& out) {
    uint64_t hash = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) { hash ^= v; hash *= 1099511628211ULL; };

    for (const auto& pa : prog.attribs) {
        if (pa.location < 0 || pa.location >= 16) continue;
        const uint32_t loc = static_cast<uint32_t>(pa.location);
        const VulkanFastAttrRef& a = attrs[loc];
        const uint32_t binding = out.desc.binding_count;
        if (binding >= 16) return false;

        const bool enabled = ((active_mask & (1u << loc)) != 0) && a.enabled && a.vbo_id != 0 && a.vbo_data != nullptr;
        if (enabled) {
            bool is_sint = false, is_uint = false;
            const VkFormat format = gl_attr_to_vk_format(a.size, a.type, a.normalized != 0, is_sint, is_uint);
            const uint32_t component = static_cast<uint32_t>(gl_type_size(a.type));
            const uint32_t tightly = std::clamp<uint32_t>(a.size, 1, 4) * component;
            const uint32_t stride = (a.stride > 0) ? static_cast<uint32_t>(a.stride) : tightly;
            if (format == VK_FORMAT_UNDEFINED || a.pointer_offset >= a.vbo_size ||
                stride > g_vk.device_props.limits.maxVertexInputBindingStride ||
                ((a.pointer_offset | stride) & (component - 1)) != 0) {
                return false;
            }
            if (!indexed) {
                const uint64_t end = a.pointer_offset + (uint64_t{first_vertex} + count - 1) * stride + tightly;
                if (end > a.vbo_size) return false; // the slow path fills in what is missing
            }
            VkDeviceSize base = 0;
            if (!resolve_buffer(f, a.vbo_id, a.vbo_version, a.vbo_mutations, a.vbo_data, a.vbo_size,
                                out.buffers[binding], base)) {
                return false;
            }
            out.offsets[binding] = base + a.pointer_offset;
            if (is_sint) out.sint_mask |= (1u << loc);
            if (is_uint) out.uint_mask |= (1u << loc);
            out.desc.bindings[binding] = {binding, stride, VK_VERTEX_INPUT_RATE_VERTEX};
            out.desc.attrs[out.desc.attr_count++] = {loc, binding, format, 0};
            mix(loc); mix(static_cast<uint64_t>(format)); mix(stride);
        } else {
            // A constant: one value for the whole draw
            ConstantAttrib& c = g_vk.constant_attribs[loc];
            if (c.frame != g_vk.total_frames || std::memcmp(c.value, a.default_val, sizeof(c.value)) != 0) {
                const VulkanUploadSlice slice = alloc_upload_slice(f, sizeof(c.value), 16);
                if (!slice.cpu_ptr) return false;
                std::memcpy(slice.cpu_ptr, a.default_val, sizeof(c.value));
                std::memcpy(c.value, a.default_val, sizeof(c.value));
                c.frame = g_vk.total_frames;
                c.buffer = slice.buffer;
                c.offset = slice.offset;
            }
            out.buffers[binding] = c.buffer;
            out.offsets[binding] = c.offset;
            out.desc.bindings[binding] = {binding, 0, VK_VERTEX_INPUT_RATE_INSTANCE};
            out.desc.attrs[out.desc.attr_count++] = {loc, binding, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
            mix(loc); mix(~0ULL);
        }
        out.desc.binding_count++;
    }
    out.desc.layout_hash = hash;
    return true;
}

bool fast_topology(uint32_t gl_mode, VkPrimitiveTopology& out) {
    switch (gl_mode) {
        case kGlTriangles:     out = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; return true;
        case kGlTriangleStrip: out = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; return true;
        case kGlLines:         out = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; return true;
        case kGlLineStrip:     out = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; return true;
        case kGlPoints:        out = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; return true;
        default:               return false;
    }
}

// What the upscaler has to know of a draw of the scene: the camera, and the mesh when it can move by itself.
void observe_scene_draw(const VulkanProgram& prog, const VulkanRenderState& state, const uint8_t* uniforms, uint32_t bytes,
                        const FastVertexInput& vi, VkPrimitiveTopology topology, bool indexed, VkBuffer index_buffer,
                        VkDeviceSize index_offset, uint32_t index_type, uint32_t first_vertex, uint32_t count, uint64_t mesh) {
    if (!state.depth_write || !state.depth_test) return;
    const fsr::ProgramInfo& info = prog.matrices;
    if (!g_vk.scene_open) { // a menu until now: the next frame has a scene
        if (info.has_camera()) g_vk.scene_expected = true;
        return;
    }
    const std::array<float, 4> viewport = scaled_viewport();
    MoverDraw m;
    m.index = scene_motion().draw(info, uniforms, bytes, viewport.data(), mesh);
    if (m.index == fsr::SceneMotion::kNotAMover) return;
    m.skinned = info.skinned();
    const int32_t locations[3] = {info.position_at, info.bones_at, info.weights_at};
    for (uint32_t i = 0; i < (m.skinned ? 3u : 1u); ++i) {
        const VkVertexInputAttributeDescription* a = std::find_if(vi.desc.attrs, vi.desc.attrs + vi.desc.attr_count,
            [&](const auto& d) { return d.location == static_cast<uint32_t>(locations[i]); });
        if (a == vi.desc.attrs + vi.desc.attr_count) return;
        m.bindings[i] = vi.desc.bindings[a->binding];
        m.bindings[i].binding = i;
        m.formats[i] = a->format;
        m.buffers[i] = vi.buffers[a->binding];
        m.offsets[i] = vi.offsets[a->binding];
    }
    m.topology = topology;
    if (indexed) m.index_buffer = index_buffer;
    m.index_offset = index_offset;
    m.index_type = index_type == kGlUnsignedInt ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    m.first_vertex = first_vertex;
    m.count = count;
    add_mover_draw(m);
}

// The same mesh has the same name in every frame.
uint64_t mesh_name(const VulkanProgram& prog, const VulkanFastAttrRef attrs[16], const VulkanFastEboRef& ebo, bool indexed,
                   uint32_t first_vertex, uint32_t count) {
    if (!prog.matrices.mover()) return 0;
    const VulkanFastAttrRef& position = attrs[prog.matrices.position_at];
    uint64_t h = 14695981039346656037ULL;
    for (const uint64_t v : {uint64_t{position.vbo_id}, uint64_t{position.pointer_offset}, uint64_t{indexed ? ebo.ebo_id : 0},
                             uint64_t{indexed ? ebo.index_byte_offset : first_vertex}, uint64_t{count}}) {
        h = (h ^ v) * 1099511628211ULL;
        h ^= h >> 32;
    }
    return h;
}

} // namespace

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
                      uint64_t /*uniform_version*/,
                      const uint32_t bound_tex_ids[8],
                      uint32_t active_attr_mask,
                      const VulkanFastAttrRef attrs[16],
                      const VulkanFastVaoLayout* vao_hint,
                      uint32_t eff_uniform_bytes) {
    if (count == 0 || !ensure_frame_open() || !draw_target_exists()) return;
    VulkanProgram* prog_ptr = lookup_program_fast(prog_id);
    if (!prog_ptr || !prog_ptr->valid) return;
    VulkanProgram& prog = *prog_ptr;
    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    const uint32_t uniform_size = (eff_uniform_bytes > 0) ? eff_uniform_bytes : uniform_bytes;

    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool fast = fast_topology(gl_mode, topology);
    uint32_t draw_count = count;
    VkBuffer index_buffer = VK_NULL_HANDLE;
    VkDeviceSize index_offset = 0;
    if (indexed) {
        if (!ebo.ebo_data || ebo.index_byte_offset >= ebo.ebo_size) return;
        const size_t index_bytes = gl_type_size(index_type);
        const size_t available = (ebo.ebo_size - static_cast<size_t>(ebo.index_byte_offset)) / index_bytes;
        draw_count = static_cast<uint32_t>(std::min<size_t>(count, available));
        if (draw_count == 0) return;
        fast = fast && ebo.ebo_id != 0 && (index_type == kGlUnsignedShort || index_type == kGlUnsignedInt) &&
               (ebo.index_byte_offset % index_bytes) == 0 &&
               resolve_buffer(f, ebo.ebo_id, ebo.ebo_version, ebo.ebo_mutations, ebo.ebo_data, ebo.ebo_size,
                              index_buffer, index_offset);
        index_offset += ebo.index_byte_offset;
    }
    FastVertexInput vi;
    fast = fast && build_fast_vertex_input(f, prog, active_attr_mask, attrs, first_vertex, draw_count, indexed, vi);

    if (!fast) {
        VulkanVertexAttrDraw converted[16]{};
        for (int i = 0; i < 16; ++i) {
            const auto& a = attrs[i];
            converted[i].size = static_cast<int32_t>(a.size);
            converted[i].type = a.type;
            converted[i].normalized = (a.normalized != 0);
            converted[i].stride = static_cast<int32_t>(a.stride);
            if (a.enabled && a.vbo_data && a.pointer_offset < a.vbo_size) {
                converted[i].base_ptr = a.vbo_data + a.pointer_offset;
                converted[i].available_bytes = a.vbo_size - static_cast<size_t>(a.pointer_offset);
            }
            std::memcpy(converted[i].default_val, a.default_val, sizeof(converted[i].default_val));
        }
        draw_vulkan(prog_id, state, gl_mode, first_vertex, draw_count, indexed, index_type,
                    indexed ? ebo.ebo_data + ebo.index_byte_offset : nullptr,
                    indexed ? ebo.ebo_size - static_cast<size_t>(ebo.index_byte_offset) : 0,
                    uniform_data, uniform_size, bound_tex_ids, active_attr_mask, converted);
        return;
    }

    DrawTextures tex;
    resolve_textures(bound_tex_ids, tex);
    const VulkanUploadSlice uniforms = upload_uniforms(f, prog, uniform_data, uniform_size);
    if (!uniforms.cpu_ptr) return;
    if (!bind_draw(f, prog, state, topology, tex, uniforms, vi.desc, vi.sint_mask, vi.uint_mask,
                   vao_hint ? vao_hint->state_seq : UINT64_MAX)) {
        return;
    }

    if (g_vk.scene.upscaler && g_vk.bound_fbo == 0 && (g_vk.scene_open || !g_vk.scene_expected)) {
        observe_scene_draw(prog, state, uniform_data, uniform_size, vi, topology, indexed, index_buffer, index_offset, index_type,
                           first_vertex, draw_count, mesh_name(prog, attrs, ebo, indexed, first_vertex, draw_count));
    }

    const uint32_t bindings = vi.desc.binding_count;
    if (bindings > 0 && (bindings != g_vk.bound_vb_count ||
                         !std::equal(vi.buffers, vi.buffers + bindings, g_vk.bound_vbs) ||
                         !std::equal(vi.offsets, vi.offsets + bindings, g_vk.bound_vb_offs))) {
        vkCmdBindVertexBuffers(f.cmd, 0, bindings, vi.buffers, vi.offsets);
        g_vk.bound_vb_count = bindings;
        std::copy_n(vi.buffers, bindings, g_vk.bound_vbs);
        std::copy_n(vi.offsets, bindings, g_vk.bound_vb_offs);
    }
    if (indexed) {
        const VkIndexType type = (index_type == kGlUnsignedInt) ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
        if (index_buffer != g_vk.bound_ebo || index_offset != g_vk.bound_ebo_offset || type != g_vk.bound_ebo_type) {
            vkCmdBindIndexBuffer(f.cmd, index_buffer, index_offset, type);
            g_vk.bound_ebo = index_buffer;
            g_vk.bound_ebo_offset = index_offset;
            g_vk.bound_ebo_type = type;
        }
        vkCmdDrawIndexed(f.cmd, draw_count, 1, 0, 0, 0);
    } else {
        vkCmdDraw(f.cmd, draw_count, 1, first_vertex, 0);
    }
}

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
