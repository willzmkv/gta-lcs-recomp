#if defined(LCS_ENABLE_VULKAN)

#include "vulkan_internal.h"
#include "ui/imgui_overlay.h"

#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>

namespace lcs::graphics::vulkan {

VulkanState g_vk;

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

bool is_hidden_env() {
    const char* e = std::getenv("LCS_HIDDEN_WINDOW");
    return e && e[0] == '1';
}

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

void destroy_pp_texture(VulkanTexture& tex) {
    if (!g_vk.device) return;
    if (tex.view) { vkDestroyImageView(g_vk.device, tex.view, nullptr); tex.view = VK_NULL_HANDLE; }
    if (tex.image) { vkDestroyImage(g_vk.device, tex.image, nullptr); tex.image = VK_NULL_HANDLE; }
    if (tex.memory) { vkFreeMemory(g_vk.device, tex.memory, nullptr); tex.memory = VK_NULL_HANDLE; }
    tex.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    tex.width = 0;
    tex.height = 0;
}

void destroy_postprocess_targets() {
    destroy_pp_texture(g_vk.pp_scene_copy);
    destroy_pp_texture(g_vk.pp_quarter);
    destroy_pp_texture(g_vk.pp_history);
    g_vk.pp_width = 0;
    g_vk.pp_height = 0;
    g_vk.pp_format = VK_FORMAT_UNDEFINED;
    g_vk.pp_history_valid = false;
}

bool create_pp_texture(VulkanTexture& tex, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage) {
    destroy_pp_texture(tex);
    const uint32_t tw = std::max(1u, w);
    const uint32_t th = std::max(1u, h);
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = {tw, th, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g_vk.device, &ici, nullptr, &tex.image) != VK_SUCCESS) return false;

    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(g_vk.device, tex.image, &mr);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &tex.memory) != VK_SUCCESS) {
        destroy_pp_texture(tex);
        return false;
    }
    vkBindImageMemory(g_vk.device, tex.image, tex.memory, 0);

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = tex.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = fmt;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(g_vk.device, &vci, nullptr, &tex.view) != VK_SUCCESS) {
        destroy_pp_texture(tex);
        return false;
    }
    tex.width = tw;
    tex.height = th;
    tex.mip_levels = 1;
    tex.format = fmt;
    tex.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

bool ensure_postprocess_resources(uint32_t w, uint32_t h, VkFormat fmt) {
    if (!g_vk.initialized || w == 0 || h == 0) return false;

    if (!g_vk.pp_linear_clamp_sampler) {
        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxLod = 1.0f;
        if (vkCreateSampler(g_vk.device, &sci, nullptr, &g_vk.pp_linear_clamp_sampler) != VK_SUCCESS) {
            return false;
        }
    }

    if (g_vk.pp_pipe_format != fmt) {
        auto destroy_pipe = [](VkPipeline& p) {
            if (p) { vkDestroyPipeline(g_vk.device, p, nullptr); p = VK_NULL_HANDLE; }
        };
        destroy_pipe(g_vk.pp_ps2_radiosity_pipe);
        destroy_pipe(g_vk.pp_ps2_composite_pipe);
        destroy_pipe(g_vk.pp_menu_blur_down_pipe);
        destroy_pipe(g_vk.pp_menu_blur_up_pipe);
        destroy_pipe(g_vk.pp_rain_droplet_pipe);
        destroy_pipe(g_vk.pp_video_pipe);
        g_vk.pp_pipe_format = fmt;
    }

    if (!g_vk.pp_ps2_radiosity_pipe || !g_vk.pp_ps2_composite_pipe ||
        !g_vk.pp_menu_blur_down_pipe || !g_vk.pp_menu_blur_up_pipe ||
        !g_vk.pp_rain_droplet_pipe || !g_vk.pp_video_pipe) {
        static constexpr const char* kFullscreenVS = R"(
            struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
            VSOut main(uint id : SV_VertexID) {
                float2 pos[4] = { float2(-1.0, -1.0), float2(-1.0, 1.0), float2(1.0, -1.0), float2(1.0, 1.0) };
                float2 uv[4]  = { float2(0.0, 1.0),   float2(0.0, 0.0),  float2(1.0, 1.0),  float2(1.0, 0.0) };
                VSOut o;
                o.pos = float4(pos[id], 0.0f, 1.0f);
                o.uv  = uv[id];
                return o;
            }
        )";

        static constexpr const char* kPs2RadiosityPS = R"(
            cbuffer Ps2RadCB : register(b0) {
                float4 texel_and_sub_off;
            };
            Texture2D scene_tex : register(t0);
            SamplerState lin_clamp : register(s0);
            struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

            float4 main(VSOut i) : SV_TARGET {
                float2 uv  = i.uv;
                float2 t   = texel_and_sub_off.xy;
                float2 sub = texel_and_sub_off.zw;

                float3 box4 = 0.25f * (
                    scene_tex.Sample(lin_clamp, uv).rgb +
                    scene_tex.Sample(lin_clamp, uv + float2(sub.x, 0.0f)).rgb +
                    scene_tex.Sample(lin_clamp, uv + sub).rgb +
                    scene_tex.Sample(lin_clamp, uv + float2(0.0f, sub.y)).rgb
                );

                float2 r1 = t * 1.75f;
                float2 r2 = t * 3.75f;
                float3 ring1 = 0.25f * (
                    scene_tex.Sample(lin_clamp, uv + float2( r1.x,  r1.y)).rgb +
                    scene_tex.Sample(lin_clamp, uv + float2(-r1.x,  r1.y)).rgb +
                    scene_tex.Sample(lin_clamp, uv + float2( r1.x, -r1.y)).rgb +
                    scene_tex.Sample(lin_clamp, uv + float2(-r1.x, -r1.y)).rgb
                );
                float3 ring2 = 0.25f * (
                    scene_tex.Sample(lin_clamp, uv + float2( r2.x,  0.0f)).rgb +
                    scene_tex.Sample(lin_clamp, uv + float2(-r2.x,  0.0f)).rgb +
                    scene_tex.Sample(lin_clamp, uv + float2( 0.0f,  r2.y)).rgb +
                    scene_tex.Sample(lin_clamp, uv + float2( 0.0f, -r2.y)).rgb
                );

                float3 soft_scene = box4 * 0.45f + ring1 * 0.35f + ring2 * 0.20f;
                float luma = dot(soft_scene, float3(0.299f, 0.587f, 0.114f));
                float peak_c = max(soft_scene.r, max(soft_scene.g, soft_scene.b));
                float hi_mask = smoothstep(0.38f, 0.90f, max(luma, peak_c * 0.78f));
                float3 rad_out = soft_scene * (0.28f + 0.72f * hi_mask) * hi_mask;
                return float4(rad_out, hi_mask);
            }
        )";

        static constexpr const char* kPs2CompositePS = R"(
            cbuffer Ps2CompCB : register(b0) {
                float4 c_blur_rgb;
                float4 c_final_rgb;
                float4 c_trail_tint;
                float4 c_motion_params;
                float4 c_uv_scales;
                float4 c_shake;
            };
            Texture2D scene_tex   : register(t0);
            Texture2D rad_tex     : register(t1);
            Texture2D history_tex : register(t2);
            SamplerState lin_clamp : register(s0);
            struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

            float4 main(VSOut i) : SV_TARGET {
                float2 uv  = i.uv;
                float2 sub = c_uv_scales.zw;

                float3 c00 = scene_tex.Sample(lin_clamp, uv).rgb;
                float3 c10 = scene_tex.Sample(lin_clamp, uv + float2(sub.x, 0.0f)).rgb;
                float3 c11 = scene_tex.Sample(lin_clamp, uv + sub).rgb;
                float3 c01 = scene_tex.Sample(lin_clamp, uv + float2(0.0f, sub.y)).rgb;
                float3 box4 = 0.25f * (c00 + c10 + c11 + c01);
                float3 cur_col = lerp(c00, box4, saturate(c_motion_params.w));

                float speed_f = c_motion_params.x;
                if (speed_f > 0.001f) {
                    float2 to_center = float2(0.5f, 0.52f) - uv;
                    float edge_weight = smoothstep(0.10f, 0.70f, length(to_center));
                    float2 step_uv = to_center * (0.0374f * speed_f * edge_weight);
                    float2 jit = c_shake.xy * edge_weight;
                    float3 r_acc = cur_col * 0.20f;
                    r_acc += scene_tex.Sample(lin_clamp, uv + step_uv * 0.17f + jit * 0.5f).rgb * 0.17f;
                    r_acc += scene_tex.Sample(lin_clamp, uv + step_uv * 0.33f + jit).rgb * 0.15f;
                    r_acc += scene_tex.Sample(lin_clamp, uv + step_uv * 0.50f + jit).rgb * 0.14f;
                    r_acc += scene_tex.Sample(lin_clamp, uv + step_uv * 0.67f + jit).rgb * 0.12f;
                    r_acc += scene_tex.Sample(lin_clamp, uv + step_uv * 0.83f + jit).rgb * 0.11f;
                    r_acc += scene_tex.Sample(lin_clamp, uv + step_uv * 1.00f + jit).rgb * 0.11f;
                    cur_col = r_acc;
                }

                float3 blur_rgb   = c_blur_rgb.xyz;
                float rad_int     = c_blur_rgb.w;
                float col_int     = c_final_rgb.w;
                float blur_peak   = max(blur_rgb.r, max(blur_rgb.g, blur_rgb.b));
                float3 blur_dir   = (blur_peak > 0.001f) ? (blur_rgb / blur_peak) : float3(1.0f, 1.0f, 1.0f);
                float cool_day    = saturate((blur_dir.b - blur_dir.r) * 1.6f) * saturate((blur_dir.g - blur_dir.r) * 1.4f);
                float3 atmos_dir  = saturate(blur_dir + cool_day * float3(-0.04f, -0.02f, 0.16f));
                float tint_w      = saturate(blur_peak * 1.45f) * saturate(col_int);
                float3 ps2_atmos_grade = lerp(float3(1.0f, 1.0f, 1.0f), atmos_dir, 0.40f * tint_w);

                if (rad_int > 0.001f) {
                    float4 rad_sample = rad_tex.Sample(lin_clamp, uv);
                    float3 rad_tint = lerp(float3(0.92f, 0.98f, 1.04f), atmos_dir, 0.58f * tint_w);
                    float3 add_glow = rad_sample.rgb * rad_tint * (0.42f * rad_int);
                    cur_col = saturate(cur_col + add_glow * (1.0f - 0.50f * cur_col));
                }

                if (col_int > 0.001f) {
                    float scene_luma = dot(box4, float3(0.299f, 0.587f, 0.114f));
                    float mid_hi_w = smoothstep(0.05f, 0.65f, scene_luma);
                    float3 graded = cur_col * lerp(float3(1.0f, 1.0f, 1.0f), ps2_atmos_grade, mid_hi_w);
                    float3 haze_col = lerp(blur_rgb, atmos_dir * blur_peak, 0.65f * cool_day);
                    graded += haze_col * (0.10f * tint_w * mid_hi_w) * (1.0f - graded);
                    float3 contrast_col = smoothstep(0.0f, 1.0f, saturate(graded));
                    cur_col = saturate(lerp(graded, contrast_col, 0.08f * saturate(col_int)));
                }

                float trail_p = c_trail_tint.w;
                if (trail_p > 0.001f) {
                    float2 hist_uv = uv;
                    float drunk_f = c_motion_params.y;
                    if (drunk_f > 0.001f) {
                        float ph = c_motion_params.z;
                        hist_uv += float2(sin(uv.y * 10.0f + ph * 3.2f), cos(uv.x * 10.0f + ph * 2.7f)) * (0.0045f * drunk_f);
                    }
                    float3 hist_col = history_tex.Sample(lin_clamp, hist_uv).rgb * c_trail_tint.xyz;
                    cur_col = lerp(cur_col, hist_col, saturate(trail_p));
                }

                return float4(cur_col, 1.0f);
            }
        )";

        static constexpr const char* kMenuBlurDownPS = R"(
            cbuffer MenuBlurCB : register(b0) { float4 texel; };
            Texture2D scene_tex : register(t0);
            SamplerState lin_clamp : register(s0);
            struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
            float4 main(VSOut i) : SV_TARGET {
                float2 t = texel.xy;
                float3 c = scene_tex.Sample(lin_clamp, i.uv + t * float2(-1.0, -1.0)).rgb +
                           scene_tex.Sample(lin_clamp, i.uv + t * float2( 1.0, -1.0)).rgb +
                           scene_tex.Sample(lin_clamp, i.uv + t * float2(-1.0,  1.0)).rgb +
                           scene_tex.Sample(lin_clamp, i.uv + t * float2( 1.0,  1.0)).rgb;
                float3 r1 = float3(0.0f, 0.0f, 0.0f);
                float3 r2 = float3(0.0f, 0.0f, 0.0f);
                [unroll] for (int k = 0; k < 8; ++k) {
                    float a = k * 0.785398f + 0.39f;
                    float2 d = float2(cos(a), sin(a));
                    r1 += scene_tex.Sample(lin_clamp, i.uv + d * t * 5.0f).rgb;
                    r2 += scene_tex.Sample(lin_clamp, i.uv + d.yx * float2(1.0, -1.0) * t * 10.0f).rgb;
                }
                return float4(c * 0.25f * 0.36f + r1 * 0.125f * 0.36f + r2 * 0.125f * 0.28f, 1.0f);
            }
        )";

        static constexpr const char* kMenuBlurUpPS = R"(
            cbuffer MenuBlurCB : register(b0) { float4 qtexel; float4 amount; };
            Texture2D scene_tex : register(t0);
            Texture2D blur_tex : register(t1);
            SamplerState lin_clamp : register(s0);
            struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
            float4 main(VSOut i) : SV_TARGET {
                static const float2 kDisc[12] = {
                    float2(-0.326, -0.406), float2(-0.840, -0.074), float2(-0.696,  0.457), float2(-0.203,  0.621),
                    float2( 0.962, -0.195), float2( 0.473, -0.480), float2( 0.519,  0.767), float2( 0.185, -0.893),
                    float2( 0.507,  0.064), float2( 0.896,  0.412), float2(-0.322, -0.933), float2(-0.792, -0.598)
                };
                float3 b = blur_tex.Sample(lin_clamp, i.uv).rgb;
                [unroll] for (int k = 0; k < 12; ++k)
                    b += blur_tex.Sample(lin_clamp, i.uv + kDisc[k] * qtexel.xy * 3.2f).rgb;
                b /= 13.0f;
                float3 s = scene_tex.Sample(lin_clamp, i.uv).rgb;
                return float4(lerp(s, b, saturate(amount.x)), 1.0f);
            }
        )";

        static constexpr const char* kDropVS = R"(
            struct VSIn {
                [[vk::location(0)]] float2 pos    : POSITION;
                [[vk::location(1)]] float2 local  : TEXCOORD0;
                [[vk::location(2)]] float4 uvRect : TEXCOORD1;
                [[vk::location(3)]] float4 props  : TEXCOORD2;
            };
            struct VSOut {
                float4 pos    : SV_POSITION;
                float2 local  : TEXCOORD0;
                float4 uvRect : TEXCOORD1;
                float4 props  : TEXCOORD2;
            };
            VSOut main(VSIn i) {
                VSOut o;
                o.pos = float4(i.pos, 0.0f, 1.0f);
                o.local = i.local;
                o.uvRect = i.uvRect;
                o.props = i.props;
                return o;
            }
        )";

        static constexpr const char* kDropPS = R"(
            cbuffer DropConsts : register(b0) {
                float4 uvBounds;
                float4 texelSize;
            };
            Texture2D<float4> sceneTex : register(t0);
            SamplerState sceneSampler : register(s0);
            struct VSOut {
                float4 pos    : SV_POSITION;
                float2 local  : TEXCOORD0;
                float4 uvRect : TEXCOORD1;
                float4 props  : TEXCOORD2;
            };
            float4 main(VSOut i) : SV_TARGET {
                float2 p = i.local;
                const float trail = saturate(i.props.y);
                const float seed = i.props.z;
                const float taper = 1.0f + trail * 0.42f * saturate(0.45f - p.y * 0.5f);
                p.x *= taper;
                const float ang = atan2(p.y, p.x);
                const float phase = seed * 6.2831853f;
                const float wobble = 1.0f + 0.045f * sin(ang * 2.0f + phase) + 0.025f * cos(ang * 3.0f - phase * 1.7f);
                const float2 q = p / wobble;
                const float r2 = dot(q, q);
                if (r2 >= 1.0f) discard;

                const float r = sqrt(r2);
                const float z = sqrt(max(0.0f, 1.0f - r2));
                const float3 n = normalize(float3(q.x, q.y, z * 0.72f));

                const float2 uvMargin = texelSize.xy * 0.5f;
                const float2 uvLo = uvBounds.xy + uvMargin;
                const float2 uvHi = uvBounds.zw - uvMargin;
                const float lens = 0.85f + 0.35f * (1.0f - z);
                const float2 refractUv = i.uvRect.xy - n.xy * i.uvRect.zw * lens;

                float3 col = sceneTex.Sample(sceneSampler, clamp(refractUv, uvLo, uvHi)).rgb;
                const float fringe = smoothstep(0.45f, 0.95f, r) * 0.14f;
                if (fringe > 0.001f) {
                    const float2 disp = n.xy * i.uvRect.zw * fringe;
                    const float rChan = sceneTex.Sample(sceneSampler, clamp(refractUv - disp, uvLo, uvHi)).r;
                    const float bChan = sceneTex.Sample(sceneSampler, clamp(refractUv + disp, uvLo, uvHi)).b;
                    col.r = lerp(col.r, rChan, 0.45f);
                    col.b = lerp(col.b, bChan, 0.45f);
                }

                const float rimDark = smoothstep(0.58f, 0.96f, r) * 0.15f;
                const float fresnel = pow(1.0f - saturate(n.z), 3.0f);
                const float spec = pow(saturate(dot(n, normalize(float3(-0.32f, -0.58f, 0.75f)))), 18.0f) * 0.30f;
                const float caustic = pow(saturate(dot(n, normalize(float3(0.22f, 0.74f, 0.63f)))), 7.0f) * 0.12f;
                col = saturate(col * (1.0f - rimDark) + (spec + caustic + fresnel * 0.05f) * (0.75f + 0.25f * i.props.w));

                const float edgeAlpha = 1.0f - smoothstep(0.84f, 1.0f, r);
                return float4(col, saturate(edgeAlpha * i.props.x));
            }
        )";

        if (!g_vk.pp_ps2_radiosity_pipe) {
            g_vk.pp_ps2_radiosity_pipe = create_postprocess_pipeline(
                kFullscreenVS, kPs2RadiosityPS, "pp_ps2_radiosity", fmt,
                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false);
        }
        if (!g_vk.pp_ps2_composite_pipe) {
            g_vk.pp_ps2_composite_pipe = create_postprocess_pipeline(
                kFullscreenVS, kPs2CompositePS, "pp_ps2_composite", fmt,
                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false);
        }
        if (!g_vk.pp_menu_blur_down_pipe) {
            g_vk.pp_menu_blur_down_pipe = create_postprocess_pipeline(
                kFullscreenVS, kMenuBlurDownPS, "pp_menu_blur_down", fmt,
                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false);
        }
        if (!g_vk.pp_menu_blur_up_pipe) {
            g_vk.pp_menu_blur_up_pipe = create_postprocess_pipeline(
                kFullscreenVS, kMenuBlurUpPS, "pp_menu_blur_up", fmt,
                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false);
        }
        if (!g_vk.pp_rain_droplet_pipe) {
            VkVertexInputBindingDescription bind{0, 48, VK_VERTEX_INPUT_RATE_VERTEX};
            VkVertexInputAttributeDescription attrs[4]{
                {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
                {1, 0, VK_FORMAT_R32G32_SFLOAT, 8},
                {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
                {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32},
            };
            g_vk.pp_rain_droplet_pipe = create_postprocess_pipeline(
                kDropVS, kDropPS, "pp_rain_droplet", fmt,
                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, true, &bind, 1, attrs, 4);
        }
        if (!g_vk.pp_video_pipe) {
            static constexpr const char* kVideoPS = R"(
                cbuffer VideoCB : register(b0) { float4 fit_scale; };
                Texture2D video_tex : register(t0);
                SamplerState lin_clamp : register(s0);
                struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
                float4 main(VSOut i) : SV_TARGET {
                    float2 uv = (i.uv - 0.5f) * fit_scale.xy + 0.5f;
                    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f) {
                        return float4(0.0f, 0.0f, 0.0f, 1.0f);
                    }
                    return float4(video_tex.Sample(lin_clamp, uv).rgb, 1.0f);
                }
            )";
            g_vk.pp_video_pipe = create_postprocess_pipeline(
                kFullscreenVS, kVideoPS, "pp_video", fmt,
                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false);
        }
        if (!g_vk.pp_ps2_radiosity_pipe || !g_vk.pp_ps2_composite_pipe ||
            !g_vk.pp_menu_blur_down_pipe || !g_vk.pp_menu_blur_up_pipe ||
            !g_vk.pp_rain_droplet_pipe || !g_vk.pp_video_pipe) {
            return false;
        }
    }

    if (g_vk.pp_scene_copy.image && g_vk.pp_quarter.image && g_vk.pp_history.image &&
        g_vk.pp_width == w && g_vk.pp_height == h && g_vk.pp_format == fmt) {
        return true;
    }

    vkDeviceWaitIdle(g_vk.device);
    const uint32_t qw = std::max(1u, w / 4u);
    const uint32_t qh = std::max(1u, h / 4u);
    if (!create_pp_texture(g_vk.pp_scene_copy, w, h, fmt,
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !create_pp_texture(g_vk.pp_quarter, qw, qh, fmt,
                           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !create_pp_texture(g_vk.pp_history, w, h, fmt,
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) {
        destroy_postprocess_targets();
        return false;
    }
    g_vk.pp_width = w;
    g_vk.pp_height = h;
    g_vk.pp_format = fmt;
    g_vk.pp_history_valid = false;
    return true;
}

void destroy_swapchain() {
    destroy_postprocess_targets();
    if (!g_vk.device) return;
    for (VkImageView v : g_vk.swapchain_views) {
        if (v) vkDestroyImageView(g_vk.device, v, nullptr);
    }
    g_vk.swapchain_views.clear();
    g_vk.swapchain_images.clear();
    g_vk.swapchain_layouts.clear();
    if (g_vk.swapchain) {
        vkDestroySwapchainKHR(g_vk.device, g_vk.swapchain, nullptr);
        g_vk.swapchain = VK_NULL_HANDLE;
    }
}

bool create_swapchain(uint32_t width, uint32_t height, uint32_t sync_interval) {
    if (g_vk.offscreen_only || !g_vk.surface) {
        g_vk.swapchain_extent = {std::max(1u, width), std::max(1u, height)};
        g_vk.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
        g_vk.active_rt_width = g_vk.swapchain_extent.width;
        g_vk.active_rt_height = g_vk.swapchain_extent.height;
        return create_offscreen_color_target(g_vk.swapchain_extent.width, g_vk.swapchain_extent.height) &&
               create_depth_target(g_vk.swapchain_extent.width, g_vk.swapchain_extent.height);
    }

    VkSurfaceCapabilitiesKHR caps{};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.physical_device, g_vk.surface, &caps) != VK_SUCCESS) {
        return false;
    }

    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physical_device, g_vk.surface, &fmt_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fmt_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physical_device, g_vk.surface, &fmt_count, formats.data());

    VkSurfaceFormatKHR chosen_fmt = formats[0];
    for (const auto& f : formats) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen_fmt = f;
            break;
        }
    }

    uint32_t pm_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physical_device, g_vk.surface, &pm_count, nullptr);
    std::vector<VkPresentModeKHR> modes(pm_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physical_device, g_vk.surface, &pm_count, modes.data());

    VkPresentModeKHR chosen_pm = VK_PRESENT_MODE_FIFO_KHR;
    if (sync_interval == 0) {
        for (VkPresentModeKHR m : modes) {
            if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) { chosen_pm = m; break; }
            if (m == VK_PRESENT_MODE_MAILBOX_KHR) { chosen_pm = m; }
        }
    }

    VkExtent2D extent{};
    if (caps.currentExtent.width != UINT32_MAX && caps.currentExtent.width > 0 && caps.currentExtent.height > 0) {
        extent = caps.currentExtent;
    } else {
        extent.width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    extent.width = std::max(1u, extent.width);
    extent.height = std::max(1u, extent.height);

    uint32_t img_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) {
        img_count = caps.maxImageCount;
    }

    VkSwapchainKHR old_sc = g_vk.swapchain;
    VkSwapchainCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = g_vk.surface;
    sci.minImageCount = img_count;
    sci.imageFormat = chosen_fmt.format;
    sci.imageColorSpace = chosen_fmt.colorSpace;
    sci.imageExtent = extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = chosen_pm;
    sci.clipped = VK_TRUE;
    sci.oldSwapchain = old_sc;

    VkSwapchainKHR new_sc = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(g_vk.device, &sci, nullptr, &new_sc) != VK_SUCCESS) {
        std::cerr << "[Vulkan] vkCreateSwapchainKHR failed.\n";
        return false;
    }

    for (VkImageView v : g_vk.swapchain_views) {
        if (v) vkDestroyImageView(g_vk.device, v, nullptr);
    }
    g_vk.swapchain_views.clear();
    if (old_sc) vkDestroySwapchainKHR(g_vk.device, old_sc, nullptr);

    g_vk.swapchain = new_sc;
    g_vk.swapchain_format = chosen_fmt.format;
    g_vk.swapchain_extent = extent;
    g_vk.current_sync_interval = sync_interval;
    g_vk.active_rt_width = extent.width;
    g_vk.active_rt_height = extent.height;

    uint32_t sc_count = 0;
    vkGetSwapchainImagesKHR(g_vk.device, g_vk.swapchain, &sc_count, nullptr);
    g_vk.swapchain_images.resize(sc_count);
    vkGetSwapchainImagesKHR(g_vk.device, g_vk.swapchain, &sc_count, g_vk.swapchain_images.data());
    g_vk.swapchain_layouts.assign(sc_count, VK_IMAGE_LAYOUT_UNDEFINED);
    g_vk.swapchain_views.resize(sc_count, VK_NULL_HANDLE);

    for (uint32_t i = 0; i < sc_count; ++i) {
        VkImageViewCreateInfo vci{};
        vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vci.image = g_vk.swapchain_images[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = g_vk.swapchain_format;
        vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vci.subresourceRange.levelCount = 1;
        vci.subresourceRange.layerCount = 1;
        if (vkCreateImageView(g_vk.device, &vci, nullptr, &g_vk.swapchain_views[i]) != VK_SUCCESS) {
            return false;
        }
    }

    return create_depth_target(extent.width, extent.height);
}

void get_active_targets(VkImage& out_color_img, VkImageView& out_color_view, VkImageLayout*& out_color_layout,
                        VkFormat& out_color_fmt, VkImage& out_depth_img, VkImageView& out_depth_view,
                        VkImageLayout*& out_depth_layout, VkFormat& out_depth_fmt,
                        uint32_t& out_w, uint32_t& out_h) {
    if (g_vk.bound_fbo != 0) {
        if (g_vk.bound_fbo_color_tex != 0) {
            VulkanTexture* ftex = get_or_ready_texture(g_vk.bound_fbo_color_tex);
            if (ftex && ftex != &g_vk.white_tex && ftex->view && !ftex->is_depth) {
                out_color_img = ftex->image;
                out_color_view = ftex->view;
                out_color_layout = &ftex->layout;
                out_color_fmt = ftex->format;
                out_depth_img = VK_NULL_HANDLE;
                out_depth_view = VK_NULL_HANDLE;
                out_depth_layout = nullptr;
                out_depth_fmt = VK_FORMAT_UNDEFINED;
                out_w = ftex->width;
                out_h = ftex->height;
                return;
            }
        } else if (g_vk.bound_fbo_depth_tex != 0) {
            VulkanTexture* dtex = get_or_ready_texture(g_vk.bound_fbo_depth_tex);
            if (dtex && dtex != &g_vk.white_tex && dtex->view && dtex->is_depth) {
                out_color_img = VK_NULL_HANDLE;
                out_color_view = VK_NULL_HANDLE;
                out_color_layout = nullptr;
                out_color_fmt = VK_FORMAT_UNDEFINED;
                out_depth_img = dtex->image;
                out_depth_view = dtex->view;
                out_depth_layout = &dtex->layout;
                out_depth_fmt = dtex->format;
                out_w = dtex->width;
                out_h = dtex->height;
                return;
            }
        }
    }

    if (g_vk.offscreen_only || g_vk.swapchain_images.empty()) {
        out_color_img = g_vk.offscreen_color;
        out_color_view = g_vk.offscreen_color_view;
        out_color_layout = &g_vk.offscreen_color_layout;
        out_color_fmt = VK_FORMAT_B8G8R8A8_UNORM;
    } else {
        out_color_img = g_vk.swapchain_images[g_vk.current_image_index];
        out_color_view = g_vk.swapchain_views[g_vk.current_image_index];
        out_color_layout = &g_vk.swapchain_layouts[g_vk.current_image_index];
        out_color_fmt = g_vk.swapchain_format;
    }
    out_depth_img = g_vk.depth_image;
    out_depth_view = g_vk.depth_view;
    out_depth_layout = &g_vk.depth_layout;
    out_depth_fmt = g_vk.depth_format;
    out_w = g_vk.swapchain_extent.width;
    out_h = g_vk.swapchain_extent.height;
}

void write_screenshot_bmp(const std::string& path, VkImage src_image, VkImageLayout src_layout,
                          VkFormat fmt, uint32_t w, uint32_t h) {
    if (!src_image || w == 0 || h == 0) return;
    const size_t bytes = static_cast<size_t>(w) * h * 4;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(g_vk.device, &bci, nullptr, &buf) != VK_SUCCESS) return;
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(g_vk.device, buf, &mr);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_memory_type(
        mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &mem) != VK_SUCCESS) {
        vkDestroyBuffer(g_vk.device, buf, nullptr);
        return;
    }
    vkBindBufferMemory(g_vk.device, buf, mem, 0);

    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    transition_image_layout(f.cmd, src_image, VK_IMAGE_ASPECT_COLOR_BIT, src_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy reg{};
    reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    reg.imageSubresource.layerCount = 1;
    reg.imageExtent = {w, h, 1};
    vkCmdCopyImageToBuffer(f.cmd, src_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &reg);
    transition_image_layout(f.cmd, src_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, src_layout);

    vkEndCommandBuffer(f.cmd);
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &f.cmd;
    vkQueueSubmit(g_vk.graphics_queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(g_vk.graphics_queue);

    void* mapped = nullptr;
    vkMapMemory(g_vk.device, mem, 0, bytes, 0, &mapped);
    const auto* src = static_cast<const uint8_t*>(mapped);
    const bool is_bgra = (fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_B8G8R8A8_SRGB);
    const uint32_t row_stride = (w * 3 + 3) & ~3u;
    std::vector<uint8_t> bmp(54 + static_cast<size_t>(row_stride) * h, 0);
    auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&bmp[o], &v, 4); };
    bmp[0] = 'B'; bmp[1] = 'M';
    put32(2, static_cast<uint32_t>(bmp.size()));
    put32(10, 54); put32(14, 40);
    put32(18, w); put32(22, h);
    bmp[26] = 1; bmp[28] = 24;
    put32(34, row_stride * h);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* srow = src + static_cast<size_t>(h - 1 - y) * w * 4;
        uint8_t* drow = &bmp[54 + static_cast<size_t>(y) * row_stride];
        for (uint32_t x = 0; x < w; ++x) {
            if (is_bgra) {
                drow[x * 3 + 0] = srow[x * 4 + 0];
                drow[x * 3 + 1] = srow[x * 4 + 1];
                drow[x * 3 + 2] = srow[x * 4 + 2];
            } else {
                drow[x * 3 + 0] = srow[x * 4 + 2];
                drow[x * 3 + 1] = srow[x * 4 + 1];
                drow[x * 3 + 2] = srow[x * 4 + 0];
            }
        }
    }
    vkUnmapMemory(g_vk.device, mem);
    vkDestroyBuffer(g_vk.device, buf, nullptr);
    vkFreeMemory(g_vk.device, mem, nullptr);

    std::ofstream ofs(path, std::ios::binary);
    if (ofs) {
        ofs.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
    }

    vkResetCommandPool(g_vk.device, f.cmd_pool, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(f.cmd, &bi);
}

VkDescriptorSet get_or_alloc_desc_set(FrameContext& f,
                                      VulkanTexture* resolved_tex[kMaxSamplers],
                                      VkSampler resolved_smp[kMaxSamplers],
                                      uint32_t ubo0_range,
                                      uint8_t sto_mask = 0) {
    DescSetCacheKey key{};
    key.ubo0_range = ubo0_range;
    key.sto_mask = sto_mask & 7u;
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        key.views[i] = resolved_tex[i]->view;
        key.samplers[i] = resolved_smp[i];
    }
    if (f.last_desc_valid && key == f.last_desc_key) {
        return f.last_desc_set;
    }
    auto it = f.desc_cache.find(key);
    if (it != f.desc_cache.end()) {
        f.last_desc_valid = true;
        f.last_desc_key = key;
        f.last_desc_set = it->second;
        return it->second;
    }

    VkDescriptorSetAllocateInfo ds_ai{};
    ds_ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ds_ai.descriptorPool = f.desc_pool;
    ds_ai.descriptorSetCount = 1;
    ds_ai.pSetLayouts = &g_vk.desc_set_layout;
    VkDescriptorSet desc_set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(g_vk.device, &ds_ai, &desc_set) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }

    VkDescriptorBufferInfo bi0{f.upload_buffer, 0, ubo0_range};
    VkDescriptorBufferInfo bi1{f.upload_buffer, f.color_grade_ubo_offsets[key.sto_mask], 16};
    VkDescriptorImageInfo img_infos[kMaxSamplers]{};
    VkDescriptorImageInfo smp_infos[kMaxSamplers]{};
    VkWriteDescriptorSet writes[18]{};

    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = desc_set;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[0].pBufferInfo = &bi0;

    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = desc_set;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[1].pBufferInfo = &bi1;

    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        img_infos[i].imageView = key.views[i];
        img_infos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        writes[2 + i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[2 + i].dstSet = desc_set;
        writes[2 + i].dstBinding = 2 + i;
        writes[2 + i].descriptorCount = 1;
        writes[2 + i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[2 + i].pImageInfo = &img_infos[i];

        smp_infos[i].sampler = key.samplers[i];
        writes[10 + i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[10 + i].dstSet = desc_set;
        writes[10 + i].dstBinding = 10 + i;
        writes[10 + i].descriptorCount = 1;
        writes[10 + i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        writes[10 + i].pImageInfo = &smp_infos[i];
    }
    vkUpdateDescriptorSets(g_vk.device, 18, writes, 0, nullptr);
    f.desc_cache[key] = desc_set;
    f.last_desc_valid = true;
    f.last_desc_key = key;
    f.last_desc_set = desc_set;
    return desc_set;
}

inline void bind_dynamic_viewport_scissor_stencil(VkCommandBuffer cmd,
                                                  const VulkanRenderState& state,
                                                  uint32_t rt_w, uint32_t rt_h) {
    if (g_vk.viewport_dirty) {
        VkViewport vk_vp = g_vk.viewport;
        if (vk_vp.width <= 0.0f) vk_vp.width = static_cast<float>(rt_w);
        if (vk_vp.height <= 0.0f) vk_vp.height = static_cast<float>(rt_h);
        vk_vp.y = vk_vp.y + vk_vp.height;
        vk_vp.height = -vk_vp.height;
        vkCmdSetViewport(cmd, 0, 1, &vk_vp);
        g_vk.viewport_dirty = false;
    }
    if (g_vk.scissor_dirty || state.scissor_enabled) {
        VkRect2D sc = (state.scissor_enabled && g_vk.scissor_set)
            ? g_vk.scissor
            : VkRect2D{{0, 0}, {rt_w, rt_h}};
        if (sc.offset.x < 0) sc.offset.x = 0;
        if (sc.offset.y < 0) sc.offset.y = 0;
        vkCmdSetScissor(cmd, 0, 1, &sc);
        g_vk.scissor_dirty = state.scissor_enabled;
    }
    if (g_vk.bound_stencil_ref != state.stencil_ref) {
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, state.stencil_ref);
        g_vk.bound_stencil_ref = state.stencil_ref;
    }
    if (state.polygon_offset_fill) {
        const float units = std::isfinite(state.polygon_offset_units) ? state.polygon_offset_units : 0.0f;
        const float factor = std::isfinite(state.polygon_offset_factor) ? state.polygon_offset_factor : 0.0f;
        if (!g_vk.bound_depth_bias_valid ||
            g_vk.bound_depth_bias_const != units ||
            g_vk.bound_depth_bias_slope != factor) {
            vkCmdSetDepthBias(cmd, units, 0.0f, factor);
            g_vk.bound_depth_bias_valid = true;
            g_vk.bound_depth_bias_const = units;
            g_vk.bound_depth_bias_slope = factor;
        }
    }
}

void draw_vulkan_impl(uint32_t prog_id,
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
    if (!g_vk.initialized || !g_vk.frame_active || count == 0) return;
    if (g_vk.bound_fbo != 0 && g_vk.bound_fbo_color_tex == 0 && g_vk.bound_fbo_depth_tex == 0) return;

    VulkanProgram* prog_ptr = lookup_program_fast(prog_id);
    if (!prog_ptr || !prog_ptr->valid) return;
    VulkanProgram& prog = *prog_ptr;

    VulkanTexture* resolved_tex[kMaxSamplers]{};
    VkSampler resolved_smp[kMaxSamplers]{};
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        resolved_tex[i] = get_or_ready_texture(bound_textures[i]);
        resolved_smp[i] = get_or_create_sampler(*resolved_tex[i]);
    }

    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool expand_fan = false;
    switch (gl_mode) {
        case kGlTriangles:     topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
        case kGlTriangleStrip: topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
        case kGlTriangleFan:   topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; expand_fan = true; break;
        case kGlLines:         topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
        case kGlLineStrip:     topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
        case kGlLineLoop:      topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
        case kGlPoints:        topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
        default:               return;
    }
    if (expand_fan && count < 3) return;

    std::vector<uint32_t> indices_u32;
    uint32_t min_vtx = first_vertex;
    uint32_t max_vtx = first_vertex + count - 1;

    if (indexed) {
        if (!index_ptr) return;
        const size_t idx_sz = gl_type_size(index_type);
        if (static_cast<size_t>(count) * idx_sz > index_available_bytes) return;
        indices_u32.resize(count);
        min_vtx = UINT32_MAX;
        max_vtx = 0;
        if (index_type == kGlUnsignedShort) {
            const auto* src = static_cast<const uint16_t*>(index_ptr);
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t idx = src[i];
                indices_u32[i] = idx;
                if (idx < min_vtx) min_vtx = idx;
                if (idx > max_vtx) max_vtx = idx;
            }
        } else if (index_type == kGlUnsignedInt) {
            const auto* src = static_cast<const uint32_t*>(index_ptr);
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t idx = src[i];
                indices_u32[i] = idx;
                if (idx < min_vtx) min_vtx = idx;
                if (idx > max_vtx) max_vtx = idx;
            }
        } else if (index_type == kGlUnsignedByte) {
            const auto* src = static_cast<const uint8_t*>(index_ptr);
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t idx = src[i];
                indices_u32[i] = idx;
                if (idx < min_vtx) min_vtx = idx;
                if (idx > max_vtx) max_vtx = idx;
            }
        } else {
            return;
        }
        if (min_vtx > max_vtx) return;
    }

    const uint32_t num_verts = max_vtx - min_vtx + 1;
    if (num_verts == 0 || num_verts > 500000) return;

    if (expand_fan) {
        std::vector<uint32_t> fan_tris;
        fan_tris.reserve((count - 2) * 3);
        if (indexed) {
            for (uint32_t i = 1; i + 1 < count; ++i) {
                fan_tris.push_back(indices_u32[0] - min_vtx);
                fan_tris.push_back(indices_u32[i] - min_vtx);
                fan_tris.push_back(indices_u32[i + 1] - min_vtx);
            }
        } else {
            for (uint32_t i = 1; i + 1 < count; ++i) {
                fan_tris.push_back(0);
                fan_tris.push_back(i);
                fan_tris.push_back(i + 1);
            }
        }
        indices_u32 = std::move(fan_tris);
        indexed = true;
    } else if (indexed) {
        for (uint32_t& idx : indices_u32) {
            idx -= min_vtx;
        }
    }

    FrameContext& f = g_vk.frames[g_vk.frame_idx];

    NativeVertexInputDesc vi_desc{};
    const uint32_t num_attrs = static_cast<uint32_t>(prog.attribs.size());
    const uint32_t vtx_stride = std::max<uint32_t>(num_attrs * 16u, 16u);
    if (num_attrs > 0) {
        vi_desc.binding_count = 1;
        vi_desc.bindings[0] = {0, vtx_stride, VK_VERTEX_INPUT_RATE_VERTEX};
        uint32_t off = 0;
        for (const auto& a : prog.attribs) {
            if (a.location < 0 || a.location >= 16) continue;
            vi_desc.attrs[vi_desc.attr_count++] = {
                static_cast<uint32_t>(a.location), 0, VK_FORMAT_R32G32B32A32_SFLOAT, off
            };
            off += 16;
        }
        vi_desc.layout_hash = 0x9E3779B97F4A7C15ULL ^ (static_cast<uint64_t>(prog.attrib_mask) << 16) ^ vtx_stride;
    }

    VulkanUploadSlice vb_slice = alloc_upload_slice(f, static_cast<size_t>(num_verts) * vtx_stride, 16);
    if (!vb_slice.cpu_ptr) {
        static int s_drop_vb = 0;
        if (s_drop_vb++ < 5) std::cerr << "[VK_DROP] draw_vulkan_impl vb_slice OOM (num_verts=" << num_verts << ", stride=" << vtx_stride << ", off=" << f.upload_offset << ")\n";
        return;
    }

    auto* vb_floats = reinterpret_cast<float*>(vb_slice.cpu_ptr);
    if (num_attrs > 0) {
        for (uint32_t ai = 0; ai < num_attrs; ++ai) {
            const int32_t loc = prog.attribs[ai].location;
            if (loc < 0 || loc >= 16) continue;
            const VulkanVertexAttrDraw& a = attribs[loc];
            const bool enabled = ((active_attrib_mask & (1u << loc)) != 0) && (a.base_ptr != nullptr);
            if (!enabled) {
                for (uint32_t v = 0; v < num_verts; ++v) {
                    float* dst = vb_floats + (static_cast<size_t>(v) * num_attrs + ai) * 4;
                    dst[0] = a.default_val[0];
                    dst[1] = a.default_val[1];
                    dst[2] = a.default_val[2];
                    dst[3] = a.default_val[3];
                }
            } else {
                const size_t elem_sz = gl_type_size(a.type);
                const size_t tightly = static_cast<size_t>(std::clamp(a.size, 1, 4)) * elem_sz;
                const size_t stride = (a.stride > 0) ? static_cast<size_t>(a.stride) : tightly;
                const auto* base = static_cast<const uint8_t*>(a.base_ptr);
                for (uint32_t v = 0; v < num_verts; ++v) {
                    const size_t byte_off = static_cast<size_t>(min_vtx + v) * stride;
                    float* dst = vb_floats + (static_cast<size_t>(v) * num_attrs + ai) * 4;
                    if (byte_off + tightly <= a.available_bytes) {
                        read_attr_float4(base + byte_off, a.size, a.type, a.normalized, dst);
                    } else {
                        dst[0] = a.default_val[0];
                        dst[1] = a.default_val[1];
                        dst[2] = a.default_val[2];
                        dst[3] = a.default_val[3];
                    }
                }
            }
        }
    }

    VulkanUploadSlice ib_slice{};
    if (indexed) {
        ib_slice = alloc_upload_slice(f, indices_u32.size() * sizeof(uint32_t), 4);
        if (!ib_slice.cpu_ptr) return;
        std::memcpy(ib_slice.cpu_ptr, indices_u32.data(), indices_u32.size() * sizeof(uint32_t));
    }

    const size_t ubo_align = std::max<size_t>(256, static_cast<size_t>(g_vk.device_props.limits.minUniformBufferOffsetAlignment));
    const uint32_t ubo0_bytes = static_cast<uint32_t>(std::max<size_t>(prog.cbuffer_size, static_cast<size_t>(uniform_size)));
    VulkanUploadSlice ubo0 = alloc_upload_slice(f, ubo0_bytes, ubo_align);
    if (!ubo0.cpu_ptr) return;
    if (uniform_data && uniform_size > 0) {
        std::memcpy(ubo0.cpu_ptr, uniform_data, uniform_size);
        if (ubo0_bytes > uniform_size) {
            std::memset(ubo0.cpu_ptr + uniform_size, 0, ubo0_bytes - uniform_size);
        }
    } else {
        std::memset(ubo0.cpu_ptr, 0, ubo0_bytes);
    }

    uint8_t sto_mask = 0;
    if (g_vk.stochastic_mode > 0) {
        if (resolved_tex[0] && resolved_tex[0]->stochastic) sto_mask |= 1u;
        if (resolved_tex[1] && resolved_tex[1]->stochastic) sto_mask |= 2u;
        if (sto_mask && g_vk.stochastic_mode >= 2) sto_mask |= 4u;
    }

    VkDescriptorSet desc_set = get_or_alloc_desc_set(f, resolved_tex, resolved_smp, ubo0_bytes, sto_mask);
    if (!desc_set) return;

    ensure_rendering_begun();

    VkImage cimg = VK_NULL_HANDLE, dimg = VK_NULL_HANDLE;
    VkImageView cview = VK_NULL_HANDLE, dview = VK_NULL_HANDLE;
    VkImageLayout *clay = nullptr, *dlay = nullptr;
    VkFormat cfmt = VK_FORMAT_B8G8R8A8_UNORM, dfmt = VK_FORMAT_UNDEFINED;
    uint32_t rt_w = 1, rt_h = 1;
    get_active_targets(cimg, cview, clay, cfmt, dimg, dview, dlay, dfmt, rt_w, rt_h);

    VkPipeline pipe = get_or_create_pipeline(prog, state, topology, cfmt, dfmt, vi_desc, 0, 0);
    if (!pipe) return;

    if (g_vk.bound_pipeline != pipe) {
        vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        g_vk.bound_pipeline = pipe;
    }
    const uint32_t dyn_off = static_cast<uint32_t>(ubo0.offset);
    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeline_layout, 0, 1, &desc_set, 1, &dyn_off);
    bind_dynamic_viewport_scissor_stencil(f.cmd, state, rt_w, rt_h);

    if (num_attrs > 0) {
        VkDeviceSize vb_off = vb_slice.offset;
        vkCmdBindVertexBuffers(f.cmd, 0, 1, &vb_slice.buffer, &vb_off);
        g_vk.bound_vb_count = 0;
    }

    if (indexed) {
        vkCmdBindIndexBuffer(f.cmd, ib_slice.buffer, ib_slice.offset, VK_INDEX_TYPE_UINT32);
        g_vk.bound_ebo = VK_NULL_HANDLE;
        vkCmdDrawIndexed(f.cmd, static_cast<uint32_t>(indices_u32.size()), 1, 0, 0, 0);
    } else {
        vkCmdDraw(f.cmd, num_verts, 1, 0, 0);
    }

    ++f.draws_this_frame;
    if (prog_id < 64) ++f.prog_slow_draws[prog_id];
    ++g_vk.total_draws;
}

} // namespace

void ensure_rendering_begun() {
    if (!g_vk.frame_active || g_vk.rendering_active) return;

    VkImage cimg = VK_NULL_HANDLE, dimg = VK_NULL_HANDLE;
    VkImageView cview = VK_NULL_HANDLE, dview = VK_NULL_HANDLE;
    VkImageLayout *clay = nullptr, *dlay = nullptr;
    VkFormat cfmt = VK_FORMAT_B8G8R8A8_UNORM, dfmt = VK_FORMAT_UNDEFINED;
    uint32_t rt_w = 1, rt_h = 1;
    get_active_targets(cimg, cview, clay, cfmt, dimg, dview, dlay, dfmt, rt_w, rt_h);
    const bool has_color = (cimg != VK_NULL_HANDLE && cview != VK_NULL_HANDLE && clay != nullptr && cfmt != VK_FORMAT_UNDEFINED);
    const bool has_depth = (dimg != VK_NULL_HANDLE && dview != VK_NULL_HANDLE && dlay != nullptr && dfmt != VK_FORMAT_UNDEFINED);
    const bool has_stencil = has_depth && (dfmt == VK_FORMAT_D24_UNORM_S8_UINT || dfmt == VK_FORMAT_D32_SFLOAT_S8_UINT);
    if (!has_color && !has_depth) return;

    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    VkRenderingAttachmentInfo color_att{};
    if (has_color) {
        transition_image_layout(f.cmd, cimg, VK_IMAGE_ASPECT_COLOR_BIT, *clay, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        *clay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        color_att.imageView = cview;
        color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }

    VkRenderingAttachmentInfo depth_att{};
    VkRenderingAttachmentInfo stencil_att{};
    if (has_depth) {
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
        transition_image_layout(f.cmd, dimg, aspect, *dlay, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        *dlay = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth_att.imageView = dview;
        depth_att.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depth_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

        if (has_stencil) {
            stencil_att = depth_att;
        }
    }

    VkRenderingInfo ri{};
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea = {{0, 0}, {rt_w, rt_h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = has_color ? 1u : 0u;
    ri.pColorAttachments = has_color ? &color_att : nullptr;
    if (has_depth) ri.pDepthAttachment = &depth_att;
    if (has_stencil) ri.pStencilAttachment = &stencil_att;

    vkCmdBeginRendering(f.cmd, &ri);
    g_vk.rendering_active = true;
    g_vk.bound_pipeline = VK_NULL_HANDLE;
    g_vk.bound_ebo = VK_NULL_HANDLE;
    g_vk.bound_vb_count = 0;
    g_vk.viewport_dirty = true;
    g_vk.scissor_dirty = true;
    g_vk.bound_stencil_ref = UINT32_MAX;
    g_vk.bound_depth_bias_valid = false;
}

void end_rendering_if_active() {
    if (!g_vk.frame_active || !g_vk.rendering_active) return;
    vkCmdEndRendering(g_vk.frames[g_vk.frame_idx].cmd);
    g_vk.rendering_active = false;
    g_vk.bound_pipeline = VK_NULL_HANDLE;
}

bool init_vulkan_device(void* native_window, uint32_t width, uint32_t height) {
    if (g_vk.initialized) return true;

    g_vk.sdl_window = static_cast<SDL_Window*>(native_window);
    g_vk.offscreen_only = (g_vk.sdl_window == nullptr) || is_hidden_env();

    std::vector<const char*> inst_exts;
    if (!g_vk.offscreen_only) {
        uint32_t sdl_ext_count = 0;
        const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);
        if (sdl_exts && sdl_ext_count > 0) {
            for (uint32_t i = 0; i < sdl_ext_count; ++i) {
                inst_exts.push_back(sdl_exts[i]);
            }
        } else {
            std::cerr << "[Vulkan] SDL_Vulkan_GetInstanceExtensions failed: " << SDL_GetError()
                      << "; falling back to offscreen mode.\n";
            g_vk.offscreen_only = true;
        }
    }

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "GTA: Liberty City Stories";
    app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.pEngineName = "gta-lcs-recomp";
    app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app_info;
    ici.enabledExtensionCount = static_cast<uint32_t>(inst_exts.size());
    ici.ppEnabledExtensionNames = inst_exts.empty() ? nullptr : inst_exts.data();

    if (vkCreateInstance(&ici, nullptr, &g_vk.instance) != VK_SUCCESS) {
        std::cerr << "[Vulkan] vkCreateInstance failed.\n";
        return false;
    }

    if (!g_vk.offscreen_only && g_vk.sdl_window) {
        if (!SDL_Vulkan_CreateSurface(g_vk.sdl_window, g_vk.instance, nullptr, &g_vk.surface)) {
            std::cerr << "[Vulkan] SDL_Vulkan_CreateSurface failed: " << SDL_GetError()
                      << "; falling back to offscreen mode.\n";
            g_vk.offscreen_only = true;
        }
    }

    uint32_t gpu_count = 0;
    vkEnumeratePhysicalDevices(g_vk.instance, &gpu_count, nullptr);
    if (gpu_count == 0) {
        std::cerr << "[Vulkan] No Vulkan physical devices found.\n";
        return false;
    }
    std::vector<VkPhysicalDevice> gpus(gpu_count);
    vkEnumeratePhysicalDevices(g_vk.instance, &gpu_count, gpus.data());

    for (VkPhysicalDevice pd : gpus) {
        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qprops(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, qprops.data());
        for (uint32_t qi = 0; qi < qcount; ++qi) {
            if (!(qprops[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (!g_vk.offscreen_only && g_vk.surface) {
                VkBool32 present_ok = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(pd, qi, g_vk.surface, &present_ok);
                if (!present_ok) continue;
            }
            g_vk.physical_device = pd;
            g_vk.graphics_queue_family = qi;
            break;
        }
        if (g_vk.physical_device) break;
    }
    if (!g_vk.physical_device) {
        std::cerr << "[Vulkan] No suitable graphics queue family found.\n";
        return false;
    }

    vkGetPhysicalDeviceProperties(g_vk.physical_device, &g_vk.device_props);
    vkGetPhysicalDeviceMemoryProperties(g_vk.physical_device, &g_vk.mem_props);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = g_vk.graphics_queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &qprio;

    std::vector<const char*> dev_exts;
    if (!g_vk.offscreen_only) {
        dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    VkPhysicalDeviceVulkan13Features vk13{};
    vk13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vk13.dynamicRendering = VK_TRUE;

    VkPhysicalDeviceFeatures feats{};
    feats.samplerAnisotropy = VK_TRUE;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &vk13;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
    dci.ppEnabledExtensionNames = dev_exts.empty() ? nullptr : dev_exts.data();
    dci.pEnabledFeatures = &feats;

    if (vkCreateDevice(g_vk.physical_device, &dci, nullptr, &g_vk.device) != VK_SUCCESS) {
        std::cerr << "[Vulkan] vkCreateDevice failed.\n";
        return false;
    }
    vkGetDeviceQueue(g_vk.device, g_vk.graphics_queue_family, 0, &g_vk.graphics_queue);

    if (!create_shared_pipeline_layout()) {
        return false;
    }

    for (uint32_t i = 0; i < kFramesInFlight; ++i) {
        FrameContext& f = g_vk.frames[i];
        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.queueFamilyIndex = g_vk.graphics_queue_family;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        if (vkCreateCommandPool(g_vk.device, &cpci, nullptr, &f.cmd_pool) != VK_SUCCESS) return false;

        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = f.cmd_pool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(g_vk.device, &cbai, &f.cmd) != VK_SUCCESS) return false;

        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        vkCreateSemaphore(g_vk.device, &sci, nullptr, &f.image_available);
        vkCreateSemaphore(g_vk.device, &sci, nullptr, &f.render_finished);

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vkCreateFence(g_vk.device, &fci, nullptr, &f.in_flight);

        constexpr uint32_t kMaxSetsPerFrame = 16384;
        VkDescriptorPoolSize pool_sizes[4]{};
        pool_sizes[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kMaxSetsPerFrame};
        pool_sizes[1] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kMaxSetsPerFrame};
        pool_sizes[2] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxSetsPerFrame * kMaxSamplers};
        pool_sizes[3] = {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxSetsPerFrame * kMaxSamplers};
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets = kMaxSetsPerFrame;
        dpci.poolSizeCount = 4;
        dpci.pPoolSizes = pool_sizes;
        if (vkCreateDescriptorPool(g_vk.device, &dpci, nullptr, &f.desc_pool) != VK_SUCCESS) return false;

        if (!create_upload_ring(f, kUploadRingBytesPerFrame)) return false;
    }

    if (!create_swapchain(width, height, 1)) {
        return false;
    }

    g_vk.initialized = true;
    create_white_fallback_texture();

    g_vk.viewport = {0.0f, 0.0f, static_cast<float>(g_vk.swapchain_extent.width),
                     static_cast<float>(g_vk.swapchain_extent.height), 0.0f, 1.0f};
    g_vk.scissor = {{0, 0}, g_vk.swapchain_extent};

    if (!std::getenv("LCS_NO_IMGUI")) {
        const uint32_t img_count = g_vk.swapchain_images.empty()
            ? kFramesInFlight
            : static_cast<uint32_t>(g_vk.swapchain_images.size());
        lcs::ui_overlay::init_vulkan(
            g_vk.instance, g_vk.physical_device, g_vk.device,
            g_vk.graphics_queue_family, g_vk.graphics_queue,
            static_cast<uint32_t>(g_vk.offscreen_only ? VK_FORMAT_B8G8R8A8_UNORM : g_vk.swapchain_format),
            static_cast<uint32_t>(g_vk.depth_format),
            kFramesInFlight, img_count);
    }

    std::cout << "[Vulkan] Initialized Vulkan 1.4/1.3 Dynamic Rendering on "
              << g_vk.device_props.deviceName
              << " (" << g_vk.swapchain_extent.width << "x" << g_vk.swapchain_extent.height
              << (g_vk.offscreen_only ? ", offscreen" : ", swapchain") << ")\n";
    return true;
}

void resize_vulkan_swapchain(uint32_t width, uint32_t height) {
    if (!g_vk.initialized || width == 0 || height == 0) return;
    vkDeviceWaitIdle(g_vk.device);
    create_swapchain(width, height, g_vk.current_sync_interval);
    g_vk.viewport = {0.0f, 0.0f, static_cast<float>(g_vk.swapchain_extent.width),
                     static_cast<float>(g_vk.swapchain_extent.height), 0.0f, 1.0f};
    g_vk.scissor = {{0, 0}, g_vk.swapchain_extent};
    g_vk.viewport_dirty = true;
    g_vk.scissor_dirty = true;
    g_vk.swapchain_needs_recreate = false;
}

void wait_vulkan_frame_latency() {
    if (!g_vk.initialized) return;
    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    vkWaitForFences(g_vk.device, 1, &f.in_flight, VK_TRUE, UINT64_MAX);
}

void begin_vulkan_frame() {
    if (!g_vk.initialized || g_vk.frame_active) return;

    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    vkWaitForFences(g_vk.device, 1, &f.in_flight, VK_TRUE, UINT64_MAX);

    if (g_vk.swapchain_needs_recreate && !g_vk.offscreen_only) {
        int pw = static_cast<int>(g_vk.swapchain_extent.width);
        int ph = static_cast<int>(g_vk.swapchain_extent.height);
        if (g_vk.sdl_window) SDL_GetWindowSizeInPixels(g_vk.sdl_window, &pw, &ph);
        resize_vulkan_swapchain(static_cast<uint32_t>(std::max(1, pw)), static_cast<uint32_t>(std::max(1, ph)));
    }

    if (!g_vk.offscreen_only && g_vk.swapchain) {
        VkResult acq = vkAcquireNextImageKHR(g_vk.device, g_vk.swapchain, UINT64_MAX,
                                             f.image_available, VK_NULL_HANDLE, &g_vk.current_image_index);
        if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
            g_vk.swapchain_needs_recreate = true;
            return;
        }
    }

    vkResetFences(g_vk.device, 1, &f.in_flight);
    vkResetCommandPool(g_vk.device, f.cmd_pool, 0);
    vkResetDescriptorPool(g_vk.device, f.desc_pool, 0);
    f.desc_cache.clear();
    f.dyn_buf_cache.clear();
    f.last_desc_valid = false;
    f.last_desc_set = VK_NULL_HANDLE;
    f.upload_offset = 0;
    f.draws_this_frame = 0;
    std::memset(f.prog_draws, 0, sizeof(f.prog_draws));
    std::memset(f.prog_slow_draws, 0, sizeof(f.prog_slow_draws));
    g_vk.tex_uploads_this_frame = 0;
    flush_deferred_destroys(g_vk.total_frames);

    // Upload color grading UBO variants once per frame (w = stochastic mask 0..7)
    const size_t ubo_align = std::max<size_t>(256, static_cast<size_t>(g_vk.device_props.limits.minUniformBufferOffsetAlignment));
    for (uint32_t m = 0; m < 8; ++m) {
        VulkanUploadSlice cg = alloc_upload_slice(f, 16, ubo_align);
        if (cg.cpu_ptr) {
            float vals[4] = {g_vk.color_grade[0], g_vk.color_grade[1], g_vk.color_grade[2], static_cast<float>(m)};
            std::memcpy(cg.cpu_ptr, vals, sizeof(vals));
            f.color_grade_ubo_offsets[m] = cg.offset;
        }
    }

    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(f.cmd, &bi);

    g_vk.frame_active = true;
    g_vk.rendering_active = false;
    g_vk.bound_pipeline = VK_NULL_HANDLE;
    g_vk.viewport_dirty = true;
    g_vk.scissor_dirty = true;
    g_vk.bound_stencil_ref = UINT32_MAX;
    g_vk.bound_fbo = 0;
    g_vk.bound_fbo_color_tex = 0;
    g_vk.bound_fbo_depth_tex = 0;
    g_vk.rain_droplets_drawn_this_frame = false;
}

void clear_vulkan_targets(bool clear_color, const float color[4],
                          bool clear_depth, float depth,
                          bool clear_stencil, uint8_t stencil) {
    if (!g_vk.initialized || !g_vk.frame_active) return;
    if (g_vk.bound_fbo != 0 && g_vk.bound_fbo_color_tex == 0 && g_vk.bound_fbo_depth_tex == 0) return;
    if (!clear_color && !clear_depth && !clear_stencil) return;

    ensure_rendering_begun();

    VkImage cimg = VK_NULL_HANDLE, dimg = VK_NULL_HANDLE;
    VkImageView cview = VK_NULL_HANDLE, dview = VK_NULL_HANDLE;
    VkImageLayout *clay = nullptr, *dlay = nullptr;
    VkFormat cfmt = VK_FORMAT_B8G8R8A8_UNORM, dfmt = VK_FORMAT_UNDEFINED;
    uint32_t rt_w = 1, rt_h = 1;
    get_active_targets(cimg, cview, clay, cfmt, dimg, dview, dlay, dfmt, rt_w, rt_h);

    VkClearAttachment atts[2]{};
    uint32_t att_count = 0;

    if (clear_color && cfmt != VK_FORMAT_UNDEFINED) {
        atts[att_count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        atts[att_count].colorAttachment = 0;
        atts[att_count].clearValue.color.float32[0] = color[0];
        atts[att_count].clearValue.color.float32[1] = color[1];
        atts[att_count].clearValue.color.float32[2] = color[2];
        atts[att_count].clearValue.color.float32[3] = color[3];
        ++att_count;
    }
    if ((clear_depth || clear_stencil) && dfmt != VK_FORMAT_UNDEFINED) {
        const bool has_stencil = (dfmt == VK_FORMAT_D24_UNORM_S8_UINT || dfmt == VK_FORMAT_D32_SFLOAT_S8_UINT);
        VkImageAspectFlags aspect = 0;
        if (clear_depth) aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
        if (clear_stencil && has_stencil) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
        if (aspect != 0) {
            atts[att_count].aspectMask = aspect;
            atts[att_count].clearValue.depthStencil.depth = depth;
            atts[att_count].clearValue.depthStencil.stencil = stencil;
            ++att_count;
        }
    }

    if (att_count == 0) return;

    VkClearRect rect{};
    rect.rect = {{0, 0}, {rt_w, rt_h}};
    rect.baseArrayLayer = 0;
    rect.layerCount = 1;
    vkCmdClearAttachments(g_vk.frames[g_vk.frame_idx].cmd, att_count, atts, 1, &rect);
}

void set_vulkan_viewport(float x, float y, float width, float height, float min_depth, float max_depth) {
    if (g_vk.viewport.x != x || g_vk.viewport.y != y ||
        g_vk.viewport.width != width || g_vk.viewport.height != height ||
        g_vk.viewport.minDepth != min_depth || g_vk.viewport.maxDepth != max_depth) {
        g_vk.viewport = {x, y, width, height, min_depth, max_depth};
        g_vk.viewport_dirty = true;
    }
}

void set_vulkan_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height) {
    g_vk.scissor = {{x, y}, {width, height}};
    g_vk.scissor_set = true;
    g_vk.scissor_dirty = true;
}

void bind_vulkan_framebuffer(uint32_t fbo_id, uint32_t color_tex_id, uint32_t depth_tex_id,
                             uint32_t width, uint32_t height) {
    if (!g_vk.initialized) return;
    if (g_vk.bound_fbo == fbo_id && g_vk.bound_fbo_color_tex == color_tex_id && g_vk.bound_fbo_depth_tex == depth_tex_id) return;
    end_rendering_if_active();
    if (g_vk.frame_active && g_vk.bound_fbo != 0) {
        if (g_vk.bound_fbo_color_tex != 0) {
            VulkanTexture* prev = get_or_ready_texture(g_vk.bound_fbo_color_tex);
            if (prev && prev != &g_vk.white_tex && prev->image && !prev->is_depth) {
                transition_image_layout(g_vk.frames[g_vk.frame_idx].cmd, prev->image,
                                        VK_IMAGE_ASPECT_COLOR_BIT, prev->layout,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, prev->mip_levels);
                prev->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
        }
        if (g_vk.bound_fbo_depth_tex != 0) {
            VulkanTexture* prev_d = get_or_ready_texture(g_vk.bound_fbo_depth_tex);
            if (prev_d && prev_d != &g_vk.white_tex && prev_d->image && prev_d->is_depth) {
                transition_image_layout(g_vk.frames[g_vk.frame_idx].cmd, prev_d->image,
                                        VK_IMAGE_ASPECT_DEPTH_BIT, prev_d->layout,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1);
                prev_d->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
        }
    }
    g_vk.bound_fbo = fbo_id;
    g_vk.bound_fbo_color_tex = color_tex_id;
    g_vk.bound_fbo_depth_tex = depth_tex_id;
    if (width > 0 && height > 0) {
        g_vk.active_rt_width = width;
        g_vk.active_rt_height = height;
    }
}

void set_vulkan_color_grading(float brightness_mul, float contrast_mul, float saturation_mul) {
    g_vk.color_grade[0] = brightness_mul;
    g_vk.color_grade[1] = contrast_mul;
    g_vk.color_grade[2] = saturation_mul;
}

void set_vulkan_texture_stochastic(uint32_t tex_id, bool enabled) {
    if (tex_id < g_vk.tex_ptrs.size() && g_vk.tex_ptrs[tex_id]) {
        g_vk.tex_ptrs[tex_id]->stochastic = enabled;
        return;
    }
    auto it = g_vk.textures.find(tex_id);
    if (it != g_vk.textures.end()) it->second->stochastic = enabled;
}

void set_vulkan_stochastic_mode(int mode) { g_vk.stochastic_mode = mode; }
void set_vulkan_anisotropy(int max_anisotropy) { g_vk.max_anisotropy = std::clamp(max_anisotropy, 1, 16); }

namespace {

void copy_main_to_pp(VkCommandBuffer cmd, VkImage src_img, VkImageLayout& src_lay,
                     VulkanTexture& dst, uint32_t w, uint32_t h) {
    transition_image_layout(cmd, src_img, VK_IMAGE_ASPECT_COLOR_BIT, src_lay, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition_image_layout(cmd, dst.image, VK_IMAGE_ASPECT_COLOR_BIT, dst.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy region{};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {w, h, 1};
    vkCmdCopyImage(cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    transition_image_layout(cmd, dst.image, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    dst.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    transition_image_layout(cmd, src_img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    src_lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
}

void draw_pp_fullscreen(FrameContext& f, VkImageView target_view, uint32_t rt_w, uint32_t rt_h,
                        VkPipeline pipe, const void* cb_data, size_t cb_bytes,
                        VulkanTexture* t0, VulkanTexture* t1 = nullptr, VulkanTexture* t2 = nullptr) {
    const size_t ubo_align = std::max<size_t>(256, static_cast<size_t>(g_vk.device_props.limits.minUniformBufferOffsetAlignment));
    VulkanUploadSlice ubo = alloc_upload_slice(f, 256, ubo_align);
    if (!ubo.cpu_ptr) return;
    std::memset(ubo.cpu_ptr, 0, 256);
    if (cb_data && cb_bytes > 0) {
        std::memcpy(ubo.cpu_ptr, cb_data, std::min<size_t>(cb_bytes, 256));
    }

    VulkanTexture* resolved_tex[kMaxSamplers]{};
    VkSampler resolved_smp[kMaxSamplers]{};
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        resolved_tex[i] = &g_vk.white_tex;
        resolved_smp[i] = g_vk.pp_linear_clamp_sampler;
    }
    if (t0) resolved_tex[0] = t0;
    if (t1) resolved_tex[1] = t1;
    if (t2) resolved_tex[2] = t2;

    VkDescriptorSet desc_set = get_or_alloc_desc_set(f, resolved_tex, resolved_smp, 256);
    if (!desc_set) return;

    VkRenderingAttachmentInfo color_att{};
    color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color_att.imageView = target_view;
    color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

    VkRenderingInfo ri{};
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea = {{0, 0}, {rt_w, rt_h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &color_att;

    vkCmdBeginRendering(f.cmd, &ri);
    VkViewport vp{0.0f, static_cast<float>(rt_h), static_cast<float>(rt_w), -static_cast<float>(rt_h), 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, {rt_w, rt_h}};
    vkCmdSetViewport(f.cmd, 0, 1, &vp);
    vkCmdSetScissor(f.cmd, 0, 1, &sc);
    vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    const uint32_t dyn_off = static_cast<uint32_t>(ubo.offset);
    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeline_layout, 0, 1, &desc_set, 1, &dyn_off);
    vkCmdDraw(f.cmd, 4, 1, 0, 0);
    vkCmdEndRendering(f.cmd);
}

void draw_vulkan_rain_droplets_internal(bool copy_backbuffer) {
    if (!g_vk.initialized || !g_vk.frame_active || g_vk.rain_droplets_drawn_this_frame || g_vk.bound_fbo != 0) return;

    std::vector<float> local_drops;
    {
        std::lock_guard<std::mutex> lk(g_vk.rain_droplets_mtx);
        if (g_vk.rain_droplets_7f.empty()) return;
        local_drops = g_vk.rain_droplets_7f;
    }
    const size_t drop_count = local_drops.size() / 7;
    if (drop_count == 0) return;

    VkImage main_img = g_vk.offscreen_only ? g_vk.offscreen_color : g_vk.swapchain_images[g_vk.current_image_index];
    VkImageView main_view = g_vk.offscreen_only ? g_vk.offscreen_color_view : g_vk.swapchain_views[g_vk.current_image_index];
    VkImageLayout& main_lay = g_vk.offscreen_only ? g_vk.offscreen_color_layout : g_vk.swapchain_layouts[g_vk.current_image_index];
    VkFormat fmt = g_vk.offscreen_only ? VK_FORMAT_B8G8R8A8_UNORM : g_vk.swapchain_format;
    const uint32_t w = g_vk.swapchain_extent.width;
    const uint32_t h = g_vk.swapchain_extent.height;
    if (!main_img || !main_view || !ensure_postprocess_resources(w, h, fmt)) return;

    end_rendering_if_active();
    FrameContext& f = g_vk.frames[g_vk.frame_idx];

    if (copy_backbuffer) {
        copy_main_to_pp(f.cmd, main_img, main_lay, g_vk.pp_scene_copy, w, h);
    } else if (main_lay != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        transition_image_layout(f.cmd, main_img, VK_IMAGE_ASPECT_COLOR_BIT, main_lay, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        main_lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    struct DropVertex {
        float pos[2];
        float local[2];
        float uv_rect[4];
        float props[4];
    };
    const size_t vert_count = drop_count * 6;
    const size_t vb_bytes = vert_count * sizeof(DropVertex);
    const size_t ubo_align = std::max<size_t>(256, static_cast<size_t>(g_vk.device_props.limits.minUniformBufferOffsetAlignment));
    VulkanUploadSlice cb_slice = alloc_upload_slice(f, 256, ubo_align);
    VulkanUploadSlice vb_slice = alloc_upload_slice(f, vb_bytes, 16);
    if (!cb_slice.cpu_ptr || !vb_slice.cpu_ptr) return;

    const float fw = static_cast<float>(std::max(1u, w));
    const float fh = static_cast<float>(std::max(1u, h));
    const float inv_aspect = fh / fw;
    const float cb_data[8] = {0.0f, 0.0f, 1.0f, 1.0f, 1.0f / fw, 1.0f / fh, fw / fh, 0.0f};
    std::memset(cb_slice.cpu_ptr, 0, 256);
    std::memcpy(cb_slice.cpu_ptr, cb_data, sizeof(cb_data));

    auto* verts = reinterpret_cast<DropVertex*>(vb_slice.cpu_ptr);
    static constexpr float kQuadLocal[6][2] = {
        {-1.0f, -1.0f}, { 1.0f, -1.0f}, {-1.0f,  1.0f},
        {-1.0f,  1.0f}, { 1.0f, -1.0f}, { 1.0f,  1.0f},
    };
    for (size_t i = 0; i < drop_count; ++i) {
        const float* d = &local_drops[i * 7];
        const float x = d[0], y = d[1], ry = d[2], alpha = d[3], trail = d[4], seed = d[5], tint = d[6];
        const float rx = ry * inv_aspect;
        const float ndc_cx = x * 2.0f - 1.0f;
        const float ndc_cy = 1.0f - y * 2.0f;
        const float ndc_rx = rx * 2.0f;
        const float ndc_ry = ry * 2.0f;
        const float refr_u = rx * 1.45f;
        const float refr_v = ry * 1.45f;
        for (int k = 0; k < 6; ++k) {
            const float lx = kQuadLocal[k][0];
            const float ly = kQuadLocal[k][1];
            DropVertex& v = verts[i * 6 + k];
            v.pos[0] = ndc_cx + lx * ndc_rx;
            v.pos[1] = ndc_cy - ly * ndc_ry;
            v.local[0] = lx;
            v.local[1] = ly;
            v.uv_rect[0] = x;
            v.uv_rect[1] = y;
            v.uv_rect[2] = refr_u;
            v.uv_rect[3] = refr_v;
            v.props[0] = alpha;
            v.props[1] = trail;
            v.props[2] = seed;
            v.props[3] = tint;
        }
    }

    VulkanTexture* resolved_tex[kMaxSamplers]{};
    VkSampler resolved_smp[kMaxSamplers]{};
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        resolved_tex[i] = (i == 0) ? &g_vk.pp_scene_copy : &g_vk.white_tex;
        resolved_smp[i] = g_vk.pp_linear_clamp_sampler;
    }
    VkDescriptorSet desc_set = get_or_alloc_desc_set(f, resolved_tex, resolved_smp, 256);
    if (!desc_set) return;

    VkRenderingAttachmentInfo color_att{};
    color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color_att.imageView = main_view;
    color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

    VkRenderingInfo ri{};
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea = {{0, 0}, {w, h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &color_att;

    vkCmdBeginRendering(f.cmd, &ri);
    VkViewport vp{0.0f, fh, fw, -fh, 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, {w, h}};
    vkCmdSetViewport(f.cmd, 0, 1, &vp);
    vkCmdSetScissor(f.cmd, 0, 1, &sc);
    vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pp_rain_droplet_pipe);
    const uint32_t dyn_off = static_cast<uint32_t>(cb_slice.offset);
    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeline_layout, 0, 1, &desc_set, 1, &dyn_off);
    vkCmdBindVertexBuffers(f.cmd, 0, 1, &vb_slice.buffer, &vb_slice.offset);
    vkCmdDraw(f.cmd, static_cast<uint32_t>(vert_count), 1, 0, 0);
    vkCmdEndRendering(f.cmd);

    g_vk.bound_pipeline = VK_NULL_HANDLE;
    g_vk.bound_vb_count = 0;
    g_vk.viewport_dirty = true;
    g_vk.scissor_dirty = true;
    g_vk.rain_droplets_drawn_this_frame = true;
}

void apply_vulkan_menu_blur(float amount) {
    if (amount <= 0.003f || !g_vk.initialized || !g_vk.frame_active || g_vk.bound_fbo != 0) return;

    VkImage main_img = g_vk.offscreen_only ? g_vk.offscreen_color : g_vk.swapchain_images[g_vk.current_image_index];
    VkImageView main_view = g_vk.offscreen_only ? g_vk.offscreen_color_view : g_vk.swapchain_views[g_vk.current_image_index];
    VkImageLayout& main_lay = g_vk.offscreen_only ? g_vk.offscreen_color_layout : g_vk.swapchain_layouts[g_vk.current_image_index];
    VkFormat fmt = g_vk.offscreen_only ? VK_FORMAT_B8G8R8A8_UNORM : g_vk.swapchain_format;
    const uint32_t w = g_vk.swapchain_extent.width;
    const uint32_t h = g_vk.swapchain_extent.height;
    if (!main_img || !main_view || !ensure_postprocess_resources(w, h, fmt)) return;

    end_rendering_if_active();
    FrameContext& f = g_vk.frames[g_vk.frame_idx];

    // 1. Copy finished frame -> pp_scene_copy
    copy_main_to_pp(f.cmd, main_img, main_lay, g_vk.pp_scene_copy, w, h);

    // 2. Downsample scene -> quarter-size target with wide 20-tap filter
    const uint32_t qw = g_vk.pp_quarter.width;
    const uint32_t qh = g_vk.pp_quarter.height;
    transition_image_layout(f.cmd, g_vk.pp_quarter.image, VK_IMAGE_ASPECT_COLOR_BIT,
                            g_vk.pp_quarter.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    g_vk.pp_quarter.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    const float down_data[4] = {
        1.0f / static_cast<float>(std::max(1u, w)),
        1.0f / static_cast<float>(std::max(1u, h)),
        0.0f, 0.0f
    };
    draw_pp_fullscreen(f, g_vk.pp_quarter.view, qw, qh, g_vk.pp_menu_blur_down_pipe,
                       down_data, sizeof(down_data), &g_vk.pp_scene_copy);

    transition_image_layout(f.cmd, g_vk.pp_quarter.image, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_vk.pp_quarter.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // 3. Upsample quarter -> backbuffer through 13-tap Poisson disc, mixed with sharp copy by `amount`
    const float up_data[8] = {
        1.0f / static_cast<float>(std::max(1u, qw)),
        1.0f / static_cast<float>(std::max(1u, qh)),
        0.0f, 0.0f,
        std::clamp(amount, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f
    };
    draw_pp_fullscreen(f, main_view, w, h, g_vk.pp_menu_blur_up_pipe,
                       up_data, sizeof(up_data), &g_vk.pp_scene_copy, &g_vk.pp_quarter);

    g_vk.bound_pipeline = VK_NULL_HANDLE;
    g_vk.viewport_dirty = true;
    g_vk.scissor_dirty = true;
}

} // namespace

void apply_vulkan_ps2_post_process(const Ps2PostProcessParams& params) {
    if (!params.enabled || !g_vk.initialized || !g_vk.frame_active || g_vk.bound_fbo != 0) return;

    VkImage main_img = g_vk.offscreen_only ? g_vk.offscreen_color : g_vk.swapchain_images[g_vk.current_image_index];
    VkImageView main_view = g_vk.offscreen_only ? g_vk.offscreen_color_view : g_vk.swapchain_views[g_vk.current_image_index];
    VkImageLayout& main_lay = g_vk.offscreen_only ? g_vk.offscreen_color_layout : g_vk.swapchain_layouts[g_vk.current_image_index];
    VkFormat fmt = g_vk.offscreen_only ? VK_FORMAT_B8G8R8A8_UNORM : g_vk.swapchain_format;
    const uint32_t w = g_vk.swapchain_extent.width;
    const uint32_t h = g_vk.swapchain_extent.height;
    if (!main_img || !main_view || !ensure_postprocess_resources(w, h, fmt)) return;

    end_rendering_if_active();
    FrameContext& f = g_vk.frames[g_vk.frame_idx];

    copy_main_to_pp(f.cmd, main_img, main_lay, g_vk.pp_scene_copy, w, h);
    if (!g_vk.pp_history_valid || params.reset_history) {
        copy_main_to_pp(f.cmd, main_img, main_lay, g_vk.pp_history, w, h);
        g_vk.pp_history_valid = true;
    }

    const float inv_w = 1.0f / static_cast<float>(std::max(1u, w));
    const float inv_h = 1.0f / static_cast<float>(std::max(1u, h));
    const float ps2_sub_u = 0.188f / 640.0f;
    const float ps2_sub_v = 0.188f / 448.0f;

    if (params.radiosity_intensity > 0.001f) {
        const uint32_t qw = g_vk.pp_quarter.width;
        const uint32_t qh = g_vk.pp_quarter.height;
        transition_image_layout(f.cmd, g_vk.pp_quarter.image, VK_IMAGE_ASPECT_COLOR_BIT,
                                g_vk.pp_quarter.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        g_vk.pp_quarter.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        const float rad_cb[4] = {inv_w, inv_h, ps2_sub_u, ps2_sub_v};
        draw_pp_fullscreen(f, g_vk.pp_quarter.view, qw, qh, g_vk.pp_ps2_radiosity_pipe,
                           rad_cb, sizeof(rad_cb), &g_vk.pp_scene_copy);

        transition_image_layout(f.cmd, g_vk.pp_quarter.image, VK_IMAGE_ASPECT_COLOR_BIT,
                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        g_vk.pp_quarter.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    } else if (g_vk.pp_quarter.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        transition_image_layout(f.cmd, g_vk.pp_quarter.image, VK_IMAGE_ASPECT_COLOR_BIT,
                                g_vk.pp_quarter.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        g_vk.pp_quarter.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    struct Ps2CompConstants {
        float blur_rgb[4];
        float final_rgb[4];
        float trail_tint[4];
        float motion_params[4];
        float uv_scales[4];
        float shake[4];
    } cb{};
    cb.blur_rgb[0] = params.blur_rgb[0];
    cb.blur_rgb[1] = params.blur_rgb[1];
    cb.blur_rgb[2] = params.blur_rgb[2];
    cb.blur_rgb[3] = params.radiosity_intensity;

    cb.final_rgb[0] = params.final_color_rgb[0];
    cb.final_rgb[1] = params.final_color_rgb[1];
    cb.final_rgb[2] = params.final_color_rgb[2];
    cb.final_rgb[3] = params.color_filter_intensity;

    cb.trail_tint[0] = params.trail_tint_rgb[0];
    cb.trail_tint[1] = params.trail_tint_rgb[1];
    cb.trail_tint[2] = params.trail_tint_rgb[2];
    cb.trail_tint[3] = params.trails_persistence;

    cb.motion_params[0] = params.speed_blur_factor;
    cb.motion_params[1] = params.drunk_blur_factor;
    cb.motion_params[2] = params.anim_phase;
    cb.motion_params[3] = (params.radiosity_intensity > 0.001f) ? params.soft_focus_weight : 0.0f;

    cb.uv_scales[0] = inv_w;
    cb.uv_scales[1] = inv_h;
    cb.uv_scales[2] = ps2_sub_u;
    cb.uv_scales[3] = ps2_sub_v;

    cb.shake[0] = params.speed_shake_uv[0] * static_cast<float>(h) / static_cast<float>(std::max(1u, w));
    cb.shake[1] = params.speed_shake_uv[1];

    draw_pp_fullscreen(f, main_view, w, h, g_vk.pp_ps2_composite_pipe,
                       &cb, sizeof(cb), &g_vk.pp_scene_copy, &g_vk.pp_quarter, &g_vk.pp_history);

    // Save post-processed frame into history for next frame's trails
    copy_main_to_pp(f.cmd, main_img, main_lay, g_vk.pp_history, w, h);

    // Draw pre-HUD screen rain droplets refracting the post-processed 3D scene
    draw_vulkan_rain_droplets_internal(/*copy_backbuffer=*/true);

    g_vk.bound_pipeline = VK_NULL_HANDLE;
    g_vk.bound_vb_count = 0;
    g_vk.bound_ebo = VK_NULL_HANDLE;
    g_vk.viewport_dirty = true;
    g_vk.scissor_dirty = true;
}

void set_vulkan_rain_droplets(const float* packed_7f, size_t count) {
    std::lock_guard<std::mutex> lk(g_vk.rain_droplets_mtx);
    if (!packed_7f || count == 0) {
        g_vk.rain_droplets_7f.clear();
        return;
    }
    const size_t capped = std::min<size_t>(count, 640);
    g_vk.rain_droplets_7f.assign(packed_7f, packed_7f + capped * 7);
}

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
    draw_vulkan_impl(prog_id, state, gl_mode, first_vertex, count, indexed, index_type,
                     index_ptr, index_available_bytes, uniform_data, uniform_size,
                     bound_textures, active_attrib_mask, attribs);
}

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
    if (!g_vk.initialized || !g_vk.frame_active || count == 0) return;
    if (g_vk.bound_fbo != 0 && g_vk.bound_fbo_color_tex == 0 && g_vk.bound_fbo_depth_tex == 0) return;

    VulkanProgram* prog_ptr = lookup_program_fast(prog_id);
    if (!prog_ptr || !prog_ptr->valid) return;
    VulkanProgram& prog = *prog_ptr;

    // Fast zero-copy path requires native topology (not TRIANGLE_FAN) and native index type (U16/U32)
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool can_fast = true;
    switch (gl_mode) {
        case kGlTriangles:     topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
        case kGlTriangleStrip: topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
        case kGlLines:         topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
        case kGlLineStrip:     topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
        case kGlPoints:        topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
        default:               can_fast = false; break;
    }
    if (indexed && index_type != kGlUnsignedShort && index_type != kGlUnsignedInt) {
        can_fast = false;
    }
    if (indexed && (ebo.ebo_id == 0 || !ebo.ebo_data || ebo.index_byte_offset >= ebo.ebo_size)) {
        can_fast = false;
    }

    // Build native vertex input layout directly from cached GPU VBOs!
    NativeVertexInputDesc vi_desc{};
    VkBuffer bind_buffers[16]{};
    VkDeviceSize bind_offsets[16]{};
    uint32_t sint_mask = 0;
    uint32_t uint_mask = 0;
    FrameContext& f = g_vk.frames[g_vk.frame_idx];

    if (can_fast) {
        uint64_t lhash = 14695981039346656037ULL;
        auto mix = [&](uint64_t v) { lhash ^= v; lhash *= 1099511628211ULL; };

        for (const auto& pa : prog.attribs) {
            if (pa.location < 0 || pa.location >= 16) continue;
            const uint32_t loc = static_cast<uint32_t>(pa.location);
            const VulkanFastAttrRef& a = attrs[loc];
            const bool enabled = ((active_attr_mask & (1u << loc)) != 0) && a.enabled && a.vbo_id != 0 && a.vbo_data != nullptr;
            const uint32_t bind_idx = vi_desc.binding_count;
            if (bind_idx >= 16) { can_fast = false; break; }

            if (enabled) {
                bool is_sint = false, is_uint = false;
                VkFormat fmt = gl_attr_to_vk_format(a.size, a.type, a.normalized != 0, is_sint, is_uint);
                if (fmt == VK_FORMAT_UNDEFINED) { can_fast = false; break; }
                if (is_sint) sint_mask |= (1u << loc);
                if (is_uint) uint_mask |= (1u << loc);
                VkBuffer vbuf_handle = VK_NULL_HANDLE;
                VkDeviceSize vbuf_offset = a.pointer_offset;
                if (a.vbo_mutations > 2) {
                    // Dynamic/streaming VBO: deduplicate per (vbo_id, vbo_version) within this frame
                    // so multi-draw batches sharing a dynamic VBO only upload once instead of blowing the ring!
                    auto dit = f.dyn_buf_cache.find(a.vbo_id);
                    if (dit != f.dyn_buf_cache.end() && dit->second.version == a.vbo_version && dit->second.size >= a.vbo_size) {
                        vbuf_handle = f.upload_buffer;
                        vbuf_offset = dit->second.base_offset + a.pointer_offset;
                    } else {
                        VulkanUploadSlice vslice = alloc_upload_slice(f, a.vbo_size, 16);
                        if (!vslice.cpu_ptr) { can_fast = false; break; }
                        std::memcpy(vslice.cpu_ptr, a.vbo_data, a.vbo_size);
                        f.dyn_buf_cache[a.vbo_id] = {a.vbo_version, vslice.offset, a.vbo_size};
                        vbuf_handle = vslice.buffer;
                        vbuf_offset = vslice.offset + a.pointer_offset;
                    }
                } else {
                    CachedGpuBuffer* gbuf = get_or_upload_cached_buffer(a.vbo_id, a.vbo_version, a.vbo_data, a.vbo_size);
                    if (!gbuf) { can_fast = false; break; }
                    vbuf_handle = gbuf->buffer;
                    vbuf_offset = a.pointer_offset;
                }
                const uint32_t elem_sz = static_cast<uint32_t>(gl_type_size(a.type));
                const uint32_t stride = (a.stride > 0) ? a.stride : (std::clamp<uint32_t>(a.size, 1, 4) * elem_sz);

                vi_desc.bindings[bind_idx] = {bind_idx, stride, VK_VERTEX_INPUT_RATE_VERTEX};
                vi_desc.attrs[vi_desc.attr_count++] = {loc, bind_idx, fmt, 0};
                bind_buffers[bind_idx] = vbuf_handle;
                bind_offsets[bind_idx] = vbuf_offset;
                vi_desc.binding_count++;

                mix(loc); mix(bind_idx); mix(static_cast<uint64_t>(fmt)); mix(stride); mix(0);
            } else {
                // Disabled attribute: supply constant float4 via instance-rate stride-0 slice in upload ring!
                VulkanUploadSlice cslice = alloc_upload_slice(f, 16, 16);
                if (!cslice.cpu_ptr) { can_fast = false; break; }
                std::memcpy(cslice.cpu_ptr, a.default_val, 16);

                vi_desc.bindings[bind_idx] = {bind_idx, 0, VK_VERTEX_INPUT_RATE_INSTANCE};
                vi_desc.attrs[vi_desc.attr_count++] = {loc, bind_idx, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
                bind_buffers[bind_idx] = cslice.buffer;
                bind_offsets[bind_idx] = cslice.offset;
                vi_desc.binding_count++;

                mix(loc); mix(bind_idx); mix(static_cast<uint64_t>(VK_FORMAT_R32G32B32A32_SFLOAT)); mix(0); mix(1);
            }
        }
        vi_desc.layout_hash = lhash;
    }

    VkBuffer ebo_handle = VK_NULL_HANDLE;
    VkDeviceSize ebo_offset = ebo.index_byte_offset;
    if (can_fast && indexed) {
        if (ebo.ebo_mutations > 2) {
            const size_t idx_sz = (index_type == kGlUnsignedInt) ? 4u : 2u;
            const size_t copy_bytes = static_cast<size_t>(count) * idx_sz;
            if (ebo.index_byte_offset + copy_bytes > ebo.ebo_size) {
                can_fast = false;
            } else {
                VulkanUploadSlice eslice = alloc_upload_slice(f, copy_bytes, 4);
                if (!eslice.cpu_ptr) {
                    can_fast = false;
                } else {
                    std::memcpy(eslice.cpu_ptr, ebo.ebo_data + ebo.index_byte_offset, copy_bytes);
                    ebo_handle = eslice.buffer;
                    ebo_offset = eslice.offset;
                }
            }
        } else {
            CachedGpuBuffer* ebo_gpu = get_or_upload_cached_buffer(ebo.ebo_id, ebo.ebo_version, ebo.ebo_data, ebo.ebo_size);
            if (!ebo_gpu) {
                can_fast = false;
            } else {
                ebo_handle = ebo_gpu->buffer;
                ebo_offset = ebo.index_byte_offset;
            }
        }
    }

    if (!can_fast) {
        // Fallback to CPU-packed path for exotic formats / triangle fans / client-side arrays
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
        const void* idx_ptr = nullptr;
        size_t idx_bytes = 0;
        if (indexed && ebo.ebo_data && ebo.index_byte_offset < ebo.ebo_size) {
            idx_ptr = ebo.ebo_data + ebo.index_byte_offset;
            idx_bytes = ebo.ebo_size - static_cast<size_t>(ebo.index_byte_offset);
        }
        const uint32_t ubytes = (eff_uniform_bytes > 0) ? eff_uniform_bytes : uniform_bytes;
        draw_vulkan_impl(prog_id, state, gl_mode, first_vertex, count, indexed, index_type,
                         idx_ptr, idx_bytes, uniform_data, ubytes, bound_tex_ids,
                         active_attr_mask, converted);
        return;
    }

    // Resolve textures (O(1) dense lookup, fast-path slot == 0 -> white_tex)
    VulkanTexture* resolved_tex[kMaxSamplers]{};
    VkSampler resolved_smp[kMaxSamplers]{};
    VkSampler white_smp = get_or_create_sampler(g_vk.white_tex);
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        const uint32_t tid = bound_tex_ids[i];
        if (tid == 0) {
            resolved_tex[i] = &g_vk.white_tex;
            resolved_smp[i] = white_smp;
        } else {
            resolved_tex[i] = get_or_ready_texture(tid);
            resolved_smp[i] = get_or_create_sampler(*resolved_tex[i]);
        }
    }

    // Upload UBO b0 slice into ring
    const size_t ubo_align = std::max<size_t>(256, static_cast<size_t>(g_vk.device_props.limits.minUniformBufferOffsetAlignment));
    const uint32_t ubytes = (eff_uniform_bytes > 0) ? eff_uniform_bytes : uniform_bytes;
    const uint32_t ubo0_range = std::max<uint32_t>(prog.cbuffer_size, uniform_bytes);
    VulkanUploadSlice ubo0 = alloc_upload_slice(f, ubo0_range, ubo_align);
    if (!ubo0.cpu_ptr) return;
    if (uniform_data && ubytes > 0) {
        std::memcpy(ubo0.cpu_ptr, uniform_data, ubytes);
    }

    uint8_t sto_mask = 0;
    if (g_vk.stochastic_mode > 0) {
        if (resolved_tex[0] && resolved_tex[0]->stochastic) sto_mask |= 1u;
        if (resolved_tex[1] && resolved_tex[1]->stochastic) sto_mask |= 2u;
        if (sto_mask && g_vk.stochastic_mode >= 2) sto_mask |= 4u;
    }

    VkDescriptorSet desc_set = get_or_alloc_desc_set(f, resolved_tex, resolved_smp, ubo0_range, sto_mask);
    if (!desc_set) return;

    ensure_rendering_begun();

    VkImage cimg = VK_NULL_HANDLE, dimg = VK_NULL_HANDLE;
    VkImageView cview = VK_NULL_HANDLE, dview = VK_NULL_HANDLE;
    VkImageLayout *clay = nullptr, *dlay = nullptr;
    VkFormat cfmt = VK_FORMAT_B8G8R8A8_UNORM, dfmt = VK_FORMAT_UNDEFINED;
    uint32_t rt_w = 1, rt_h = 1;
    get_active_targets(cimg, cview, clay, cfmt, dimg, dview, dlay, dfmt, rt_w, rt_h);

    const uint64_t state_seq = vao_hint ? vao_hint->state_seq : UINT64_MAX;
    VkPipeline pipe = get_or_create_pipeline(prog, state, topology, cfmt, dfmt, vi_desc, sint_mask, uint_mask, state_seq);
    if (!pipe) return;

    if (g_vk.bound_pipeline != pipe) {
        vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        g_vk.bound_pipeline = pipe;
    }
    const uint32_t dyn_off = static_cast<uint32_t>(ubo0.offset);
    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeline_layout, 0, 1, &desc_set, 1, &dyn_off);
    bind_dynamic_viewport_scissor_stencil(f.cmd, state, rt_w, rt_h);

    if (vi_desc.binding_count > 0) {
        bool vb_same = (vi_desc.binding_count == g_vk.bound_vb_count);
        if (vb_same) {
            for (uint32_t bi = 0; bi < vi_desc.binding_count; ++bi) {
                if (bind_buffers[bi] != g_vk.bound_vbs[bi] || bind_offsets[bi] != g_vk.bound_vb_offs[bi]) {
                    vb_same = false;
                    break;
                }
            }
        }
        if (!vb_same) {
            vkCmdBindVertexBuffers(f.cmd, 0, vi_desc.binding_count, bind_buffers, bind_offsets);
            g_vk.bound_vb_count = vi_desc.binding_count;
            for (uint32_t bi = 0; bi < vi_desc.binding_count; ++bi) {
                g_vk.bound_vbs[bi] = bind_buffers[bi];
                g_vk.bound_vb_offs[bi] = bind_offsets[bi];
            }
        }
    }

    if (indexed) {
        const VkIndexType vk_it = (index_type == kGlUnsignedInt) ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
        if (ebo_handle != g_vk.bound_ebo || ebo_offset != g_vk.bound_ebo_offset || vk_it != g_vk.bound_ebo_type) {
            vkCmdBindIndexBuffer(f.cmd, ebo_handle, ebo_offset, vk_it);
            g_vk.bound_ebo = ebo_handle;
            g_vk.bound_ebo_offset = ebo_offset;
            g_vk.bound_ebo_type = vk_it;
        }
        vkCmdDrawIndexed(f.cmd, count, 1, 0, 0, 0);
    } else {
        vkCmdDraw(f.cmd, count, 1, first_vertex, 0);
    }

    ++f.draws_this_frame;
    if (prog_id < 64) ++f.prog_draws[prog_id];
    ++g_vk.total_draws;
}

void end_vulkan_frame_and_present(uint32_t sync_interval) {
    if (!g_vk.initialized || !g_vk.frame_active) return;

    if (g_vk.video_overlay_active && g_vk.bound_fbo == 0 && g_vk.video_width > 0 && g_vk.video_height > 0) {
        VkImage main_img = g_vk.offscreen_only ? g_vk.offscreen_color : g_vk.swapchain_images[g_vk.current_image_index];
        VkImageView main_view = g_vk.offscreen_only ? g_vk.offscreen_color_view : g_vk.swapchain_views[g_vk.current_image_index];
        VkImageLayout& main_lay = g_vk.offscreen_only ? g_vk.offscreen_color_layout : g_vk.swapchain_layouts[g_vk.current_image_index];
        VkFormat fmt = g_vk.offscreen_only ? VK_FORMAT_B8G8R8A8_UNORM : g_vk.swapchain_format;
        const uint32_t w = g_vk.swapchain_extent.width;
        const uint32_t h = g_vk.swapchain_extent.height;
        VulkanTexture* vtex = get_or_ready_texture(VulkanState::kVideoOverlayTexId);
        if (main_img && main_view && vtex && vtex != &g_vk.white_tex && ensure_postprocess_resources(w, h, fmt)) {
            end_rendering_if_active();
            FrameContext& vf = g_vk.frames[g_vk.frame_idx];
            if (main_lay != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
                transition_image_layout(vf.cmd, main_img, VK_IMAGE_ASPECT_COLOR_BIT, main_lay, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                main_lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }
            const float win_ar = static_cast<float>(w) / static_cast<float>(std::max(1u, h));
            const float vid_ar = static_cast<float>(g_vk.video_width) / static_cast<float>(std::max(1u, g_vk.video_height));
            float sx = 1.0f, sy = 1.0f;
            if (win_ar > vid_ar) sx = win_ar / vid_ar;
            else sy = vid_ar / win_ar;
            const float cb[4] = {sx, sy, 0.0f, 0.0f};
            draw_pp_fullscreen(vf, main_view, w, h, g_vk.pp_video_pipe, cb, sizeof(cb), vtex);
        }
    }

    if (!g_vk.loading_bar_active && g_vk.pre_overlay_hook) {
        g_vk.pre_overlay_hook();
    }

    if (!g_vk.loading_bar_active && !g_vk.video_overlay_active && g_vk.bound_fbo == 0 && !g_vk.rain_droplets_drawn_this_frame) {
        draw_vulkan_rain_droplets_internal(/*copy_backbuffer=*/true);
    }

    if (!g_vk.loading_bar_active && !g_vk.video_overlay_active && g_vk.bound_fbo == 0) {
        apply_vulkan_menu_blur(lcs::ui_overlay::menu_backdrop_blur());
    }

    if (!g_vk.loading_bar_active && g_vk.bound_fbo == 0 && lcs::ui_overlay::has_visible_overlay()) {
        ensure_rendering_begun();
        lcs::ui_overlay::render_vulkan(
            g_vk.frames[g_vk.frame_idx].cmd,
            g_vk.swapchain_extent.width,
            g_vk.swapchain_extent.height);
    }

    end_rendering_if_active();

    FrameContext& f = g_vk.frames[g_vk.frame_idx];

    if (!g_vk.screenshot_path.empty()) {
        std::string path = std::move(g_vk.screenshot_path);
        g_vk.screenshot_path.clear();
        VkImage img = g_vk.offscreen_only ? g_vk.offscreen_color : g_vk.swapchain_images[g_vk.current_image_index];
        VkImageLayout lay = g_vk.offscreen_only ? g_vk.offscreen_color_layout : g_vk.swapchain_layouts[g_vk.current_image_index];
        VkFormat fmt = g_vk.offscreen_only ? VK_FORMAT_B8G8R8A8_UNORM : g_vk.swapchain_format;
        write_screenshot_bmp(path, img, lay, fmt, g_vk.swapchain_extent.width, g_vk.swapchain_extent.height);
    }

    if (!g_vk.offscreen_only && g_vk.swapchain && !g_vk.swapchain_images.empty()) {
        VkImage sc_img = g_vk.swapchain_images[g_vk.current_image_index];
        VkImageLayout& sc_lay = g_vk.swapchain_layouts[g_vk.current_image_index];
        transition_image_layout(f.cmd, sc_img, VK_IMAGE_ASPECT_COLOR_BIT, sc_lay, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        sc_lay = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    }

    vkEndCommandBuffer(f.cmd);

    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &f.cmd;

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (!g_vk.offscreen_only && g_vk.swapchain) {
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &f.image_available;
        si.pWaitDstStageMask = &wait_stage;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &f.render_finished;
    }

    vkQueueSubmit(g_vk.graphics_queue, 1, &si, f.in_flight);

    if (!g_vk.offscreen_only && g_vk.swapchain) {
        VkPresentInfoKHR pi{};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &f.render_finished;
        pi.swapchainCount = 1;
        pi.pSwapchains = &g_vk.swapchain;
        pi.pImageIndices = &g_vk.current_image_index;
        VkResult pres = vkQueuePresentKHR(g_vk.graphics_queue, &pi);
        if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR || sync_interval != g_vk.current_sync_interval) {
            g_vk.current_sync_interval = sync_interval;
            g_vk.swapchain_needs_recreate = true;
        }
    }

    g_vk.frame_active = false;
    g_vk.rendering_active = false;
    g_vk.frame_idx = (g_vk.frame_idx + 1) % kFramesInFlight;
    ++g_vk.total_frames;
}

void set_vulkan_loading_bar(bool active, float progress) {
    g_vk.loading_bar_active = active;
    g_vk.loading_bar_progress = std::clamp(progress, 0.0f, 1.0f);
}

void present_vulkan_loading_bar(float progress) {
    set_vulkan_loading_bar(true, progress);
    if (!g_vk.initialized || g_vk.frame_active || g_vk.swapchain_extent.width < 64 || g_vk.swapchain_extent.height < 64) {
        return;
    }
    begin_vulkan_frame();
    constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    clear_vulkan_targets(true, kBlack, false, 1.0f, false, 0);
    end_vulkan_frame_and_present(0);
}

void set_vulkan_video_frame(uint32_t width, uint32_t height, const void* rgba_pixels) {
    if (!g_vk.initialized) return;
    if (width == 0 || height == 0 || !rgba_pixels) {
        clear_vulkan_video_frame();
        return;
    }
    g_vk.video_width = width;
    g_vk.video_height = height;
    g_vk.video_overlay_active = true;
    upload_vulkan_texture(VulkanState::kVideoOverlayTexId, width, height, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, rgba_pixels, false);
}

void clear_vulkan_video_frame() {
    g_vk.video_overlay_active = false;
    g_vk.video_width = 0;
    g_vk.video_height = 0;
    delete_vulkan_texture(VulkanState::kVideoOverlayTexId);
}

void shutdown_vulkan() {
    if (!g_vk.initialized) return;
    if (g_vk.device) {
        vkDeviceWaitIdle(g_vk.device);
        lcs::ui_overlay::shutdown();
        destroy_all_pipelines();
        destroy_all_resources();
        destroy_swapchain();
        for (uint32_t i = 0; i < kFramesInFlight; ++i) {
            FrameContext& f = g_vk.frames[i];
            f.desc_cache.clear();
            destroy_upload_ring(f);
            if (f.desc_pool) { vkDestroyDescriptorPool(g_vk.device, f.desc_pool, nullptr); f.desc_pool = VK_NULL_HANDLE; }
            if (f.in_flight) { vkDestroyFence(g_vk.device, f.in_flight, nullptr); f.in_flight = VK_NULL_HANDLE; }
            if (f.render_finished) { vkDestroySemaphore(g_vk.device, f.render_finished, nullptr); f.render_finished = VK_NULL_HANDLE; }
            if (f.image_available) { vkDestroySemaphore(g_vk.device, f.image_available, nullptr); f.image_available = VK_NULL_HANDLE; }
            if (f.cmd_pool) { vkDestroyCommandPool(g_vk.device, f.cmd_pool, nullptr); f.cmd_pool = VK_NULL_HANDLE; }
        }
        destroy_shared_pipeline_layout();
        vkDestroyDevice(g_vk.device, nullptr);
        g_vk.device = VK_NULL_HANDLE;
    }
    if (g_vk.surface) {
        vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, nullptr);
        g_vk.surface = VK_NULL_HANDLE;
    }
    if (g_vk.instance) {
        vkDestroyInstance(g_vk.instance, nullptr);
        g_vk.instance = VK_NULL_HANDLE;
    }
    g_vk.initialized = false;
}

bool is_vulkan_initialized() {
    return g_vk.initialized;
}

void set_vulkan_screenshot_request(const char* filepath) {
    if (filepath && filepath[0] != '\0') {
        g_vk.screenshot_path = filepath;
    }
}

void set_vulkan_pre_overlay_hook(std::function<void()> hook) {
    g_vk.pre_overlay_hook = std::move(hook);
}

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
