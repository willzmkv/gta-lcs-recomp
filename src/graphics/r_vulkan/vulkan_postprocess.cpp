#if defined(LCS_ENABLE_VULKAN)

// Full-screen passes over the finished 3D scene: the PS2 look, the rain on the lens, the pause menu's
// blur and the videos. The shaders are the Direct3D 12 backend's.

#include "vulkan_internal.h"
#include "ui/imgui_overlay.h"

#include <algorithm>
#include <cstring>
#include <iostream>

namespace lcs::graphics::vulkan {

namespace {

constexpr const char* kFullscreenQuadVS = R"(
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

constexpr const char* kPs2RadiosityPS = R"(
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

constexpr const char* kPs2CompositePS = R"(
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

constexpr const char* kMenuBlurDownPS = R"(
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

constexpr const char* kMenuBlurUpPS = R"(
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

constexpr const char* kDropVS = R"(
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

constexpr const char* kDropPS = R"(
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

constexpr const char* kVideoPS = R"(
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

struct PostprocessPipeline {
    VkPipeline VulkanState::*slot;
    const char* pixel_shader;
    const char* name;
};
constexpr PostprocessPipeline kFullscreenPipelines[] = {
    {&VulkanState::pp_ps2_radiosity_pipe, kPs2RadiosityPS, "pp_ps2_radiosity"},
    {&VulkanState::pp_ps2_composite_pipe, kPs2CompositePS, "pp_ps2_composite"},
    {&VulkanState::pp_menu_blur_down_pipe, kMenuBlurDownPS, "pp_menu_blur_down"},
    {&VulkanState::pp_menu_blur_up_pipe, kMenuBlurUpPS, "pp_menu_blur_up"},
    {&VulkanState::pp_video_pipe, kVideoPS, "pp_video"},
    {&VulkanState::pp_scene_downscale_pipe, gfx::kSceneDownscalePS, "pp_scene_downscale"},
    {&VulkanState::pp_exposure_pipe, gfx::kExposurePS, "pp_exposure"},
};

bool ensure_postprocess_pipelines(VkFormat format) {
    if (g_vk.pp_pipe_format != format) {
        for (const auto& p : kFullscreenPipelines) {
            if (g_vk.*p.slot) defer_destroy({.pipeline = g_vk.*p.slot});
            g_vk.*p.slot = VK_NULL_HANDLE;
        }
        if (g_vk.pp_rain_droplet_pipe) defer_destroy({.pipeline = g_vk.pp_rain_droplet_pipe});
        g_vk.pp_rain_droplet_pipe = VK_NULL_HANDLE;

        for (const auto& p : kFullscreenPipelines) {
            g_vk.*p.slot = create_postprocess_pipeline(kFullscreenQuadVS, p.pixel_shader, p.name, format,
                                                       VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false);
        }
        const VkVertexInputBindingDescription binding{0, 48, VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription attrs[4]{
            {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
            {1, 0, VK_FORMAT_R32G32_SFLOAT, 8},
            {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
            {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32},
        };
        g_vk.pp_rain_droplet_pipe = create_postprocess_pipeline(
            kDropVS, kDropPS, "pp_rain_droplet", format,
            VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, true, &binding, 1, attrs, 4);
        g_vk.pp_pipe_format = format; // tried once: a failed pass is skipped, not compiled again every frame
    }
    return true;
}

bool ensure_postprocess_targets() {
    const uint32_t w = g_vk.main_extent.width;
    const uint32_t h = g_vk.main_extent.height;
    const VkFormat format = g_vk.swapchain_format;
    ensure_postprocess_pipelines(format);
    if (g_vk.pp_scene_copy.image && g_vk.pp_quarter.image && g_vk.pp_history.image &&
        g_vk.pp_width == w && g_vk.pp_height == h && g_vk.pp_format == format) {
        return true;
    }
    retire_postprocess_targets();
    if (!create_texture_image(g_vk.pp_scene_copy, w, h, 1, format,
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !create_texture_image(g_vk.pp_quarter, std::max(1u, w / 4u), std::max(1u, h / 4u), 1, format,
                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !create_texture_image(g_vk.pp_history, w, h, 1, format,
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) {
        retire_postprocess_targets();
        return false;
    }
    g_vk.pp_width = w;
    g_vk.pp_height = h;
    g_vk.pp_format = format;
    return true;
}

void copy_main_to(VkCommandBuffer cmd, const MainTarget& main, VulkanTexture& dst) {
    transition_image_layout(cmd, main.image, VK_IMAGE_ASPECT_COLOR_BIT, *main.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    *main.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    transition_texture(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy region{};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {g_vk.main_extent.width, g_vk.main_extent.height, 1};
    vkCmdCopyImage(cmd, main.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    transition_texture(cmd, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

} // namespace

const char* const kFullscreenVS = kFullscreenQuadVS;

// One draw in its own pass: the vertices of `vertices`, or a full-screen quad when there are none.
void draw_pass(const PassTarget& target, VkPipeline pipeline, const void* constants, size_t constant_bytes,
               VulkanTexture* t0, VulkanTexture* t1, VulkanTexture* t2, bool keep_target,
               const VulkanUploadSlice* vertices, uint32_t vertex_count) {
    if (!pipeline) return;
    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    const VulkanUploadSlice ubo = alloc_upload_slice(f, 256, uniform_alignment());
    if (!ubo.cpu_ptr) return;
    std::memset(ubo.cpu_ptr, 0, 256);
    std::memcpy(ubo.cpu_ptr, constants, std::min<size_t>(constant_bytes, 256));

    VulkanTexture* textures[kMaxSamplers];
    VkSampler samplers[kMaxSamplers];
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        textures[i] = &g_vk.white_tex;
        samplers[i] = g_vk.pp_linear_clamp_sampler;
    }
    if (t0) textures[0] = t0;
    if (t1) textures[1] = t1;
    if (t2) textures[2] = t2;
    const VkDescriptorSet set = get_or_alloc_desc_set(f, textures, samplers, ubo.buffer, 256, 0);
    if (!set) return;

    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = keep_target ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, target.extent};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &color;
    vkCmdBeginRendering(f.cmd, &ri);

    const float w = static_cast<float>(target.extent.width);
    const float h = static_cast<float>(target.extent.height);
    const VkViewport viewport{0.0f, h, w, -h, 0.0f, 1.0f};
    vkCmdSetViewport(f.cmd, 0, 1, &viewport);
    vkCmdSetScissor(f.cmd, 0, 1, &ri.renderArea);
    vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const uint32_t offset = static_cast<uint32_t>(ubo.offset);
    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeline_layout, 0, 1, &set, 1, &offset);
    if (vertices) vkCmdBindVertexBuffers(f.cmd, 0, 1, &vertices->buffer, &vertices->offset);
    vkCmdDraw(f.cmd, vertex_count, 1, 0, 0);
    vkCmdEndRendering(f.cmd);
}

void begin_main_pass_target(const MainTarget& main) {
    const VkCommandBuffer cmd = g_vk.frames[g_vk.frame_idx].cmd;
    transition_image_layout(cmd, main.image, VK_IMAGE_ASPECT_COLOR_BIT, *main.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    *main.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    g_vk.main_cleared = true;
}

namespace {

// Scene copy -> quarter-size target
void draw_quarter(VkPipeline pipeline, const float (&constants)[4]) {
    const VkCommandBuffer cmd = g_vk.frames[g_vk.frame_idx].cmd;
    transition_texture(cmd, g_vk.pp_quarter, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    draw_pass({g_vk.pp_quarter.view, {g_vk.pp_quarter.width, g_vk.pp_quarter.height}}, pipeline,
              constants, sizeof(constants), &g_vk.pp_scene_copy, nullptr, nullptr, false);
    transition_texture(cmd, g_vk.pp_quarter, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

// A full-screen pass over the main image can run: the scene is on it and nothing covers it.
bool scene_pass_allowed() {
    return g_vk.initialized && g_vk.frame_active && !g_vk.video_overlay_active && !g_vk.loading_bar_active &&
           g_vk.bound_fbo == 0;
}

void draw_rain_droplets() {
    if (!scene_pass_allowed() || g_vk.rain_droplets_drawn_this_frame) return;
    std::vector<float> local_drops;
    {
        std::lock_guard<std::mutex> lk(g_vk.rain_droplets_mtx);
        local_drops = g_vk.rain_droplets_7f;
    }
    const size_t drop_count = local_drops.size() / 7;
    if (drop_count == 0 || !ensure_postprocess_targets() || !g_vk.pp_rain_droplet_pipe) return;

    end_rendering_if_active();
    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    const uint32_t w = g_vk.main_extent.width;
    const uint32_t h = g_vk.main_extent.height;

    struct DropVertex {
        float pos[2];
        float local[2];
        float uv_rect[4];
        float props[4];
    };
    const size_t vert_count = drop_count * 6;
    const VulkanUploadSlice vb_slice = alloc_upload_slice(f, vert_count * sizeof(DropVertex), 16);
    if (!vb_slice.cpu_ptr) return;

    const float fw = static_cast<float>(std::max(1u, w));
    const float fh = static_cast<float>(std::max(1u, h));
    const float inv_aspect = fh / fw;
    const float cb_data[8] = {0.0f, 0.0f, 1.0f, 1.0f, 1.0f / fw, 1.0f / fh, fw / fh, 0.0f};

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

    const MainTarget main = main_target();
    copy_main_to(f.cmd, main, g_vk.pp_scene_copy);
    begin_main_pass_target(main);
    draw_pass({main.view, g_vk.main_extent}, g_vk.pp_rain_droplet_pipe, cb_data, sizeof(cb_data),
              &g_vk.pp_scene_copy, nullptr, nullptr, true, &vb_slice, static_cast<uint32_t>(vert_count));
    g_vk.rain_droplets_drawn_this_frame = true;
}

void draw_exposure() {
    if (g_vk.exposure == 1.0f || !scene_pass_allowed() || !ensure_postprocess_targets() || !g_vk.pp_exposure_pipe) return;
    end_rendering_if_active();
    const MainTarget main = main_target();
    copy_main_to(g_vk.frames[g_vk.frame_idx].cmd, main, g_vk.pp_scene_copy);
    begin_main_pass_target(main);
    const float cb[4] = {g_vk.exposure, 0.0f, 0.0f, 0.0f};
    draw_pass({main.view, g_vk.main_extent}, g_vk.pp_exposure_pipe, cb, sizeof(cb), &g_vk.pp_scene_copy, nullptr, nullptr, false);
}

void draw_menu_blur(float amount) {
    if (amount <= 0.003f || !scene_pass_allowed() || !ensure_postprocess_targets()) return;
    end_rendering_if_active();
    const MainTarget main = main_target();
    copy_main_to(g_vk.frames[g_vk.frame_idx].cmd, main, g_vk.pp_scene_copy);
    begin_main_pass_target(main);

    const float down[4] = {1.0f / static_cast<float>(g_vk.main_extent.width),
                           1.0f / static_cast<float>(g_vk.main_extent.height), 0.0f, 0.0f};
    draw_quarter(g_vk.pp_menu_blur_down_pipe, down);
    const float up[8] = {1.0f / static_cast<float>(g_vk.pp_quarter.width),
                         1.0f / static_cast<float>(g_vk.pp_quarter.height), 0.0f, 0.0f,
                         std::clamp(amount, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f};
    draw_pass({main.view, g_vk.main_extent}, g_vk.pp_menu_blur_up_pipe, up, sizeof(up),
              &g_vk.pp_scene_copy, &g_vk.pp_quarter, nullptr, true);
}

void draw_video() {
    if (!g_vk.video_overlay_active || g_vk.video_width == 0 || g_vk.video_height == 0) return;
    VulkanTexture* video = get_or_ready_texture(VulkanState::kVideoOverlayTexId);
    if (!video || video == &g_vk.white_tex || !ensure_postprocess_targets()) return;
    end_rendering_if_active();
    const MainTarget main = main_target();
    begin_main_pass_target(main);
    // Scales the coordinates so the picture keeps its shape, with black bars around it.
    const float window_aspect = static_cast<float>(g_vk.main_extent.width) / static_cast<float>(g_vk.main_extent.height);
    const float video_aspect = static_cast<float>(g_vk.video_width) / static_cast<float>(g_vk.video_height);
    const float cb[4] = {std::max(1.0f, window_aspect / video_aspect), std::max(1.0f, video_aspect / window_aspect), 0.0f, 0.0f};
    draw_pass({main.view, g_vk.main_extent}, g_vk.pp_video_pipe, cb, sizeof(cb), video, nullptr, nullptr, false);
}

} // namespace

bool create_postprocess_sampler() {
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 1.0f;
    return vk_check(vkCreateSampler(g_vk.device, &sci, nullptr, &g_vk.pp_linear_clamp_sampler), "vkCreateSampler");
}

void retire_postprocess_targets() {
    retire_texture_image(g_vk.pp_scene_copy);
    retire_texture_image(g_vk.pp_quarter);
    retire_texture_image(g_vk.pp_history);
    g_vk.pp_width = 0;
    g_vk.pp_height = 0;
    g_vk.pp_format = VK_FORMAT_UNDEFINED;
    g_vk.pp_history_valid = false;
}

void retire_scene_targets() {
    retire_texture_image(g_vk.scene_color);
    retire_texture_image(g_vk.scene_depth);
    retire_texture_image(g_vk.scene_resolved);
    retire_upscaler_targets();
    g_vk.scene = {};
    g_vk.scene_built_for = {};
}

void ensure_scene_targets() {
    const VkExtent2D e = g_vk.main_extent;
    if (g_vk.scene_requested.direct()) {
        if (!g_vk.scene_built_for.direct()) retire_scene_targets();
        return;
    }
    if (g_vk.scene_built_for == g_vk.scene_requested && g_vk.scene_built_extent.width == e.width &&
        g_vk.scene_built_extent.height == e.height && g_vk.scene_built_format == g_vk.swapchain_format) {
        return; // also when it fell short of the request: tried once
    }
    retire_scene_targets();
    g_vk.scene_built_for = g_vk.scene_requested;
    g_vk.scene_built_extent = e;
    g_vk.scene_built_format = g_vk.swapchain_format;

    if (g_vk.scene_requested.upscaler) {
        if (create_upscaler_targets(g_vk.scene_requested)) {
            g_vk.scene = g_vk.scene_requested;
            return;
        }
        retire_texture_image(g_vk.scene_color);
        retire_texture_image(g_vk.scene_depth);
        retire_upscaler_targets();
    }
    const gfx::SceneQuality requested = g_vk.scene_requested.upscaler ? g_vk.scene_fallback : g_vk.scene_requested;

    const VkPhysicalDeviceLimits& dl = g_vk.device_props.limits;
    gfx::SceneLimits limits;
    limits.max_dimension = std::min({dl.maxImageDimension2D, dl.maxFramebufferWidth, dl.maxFramebufferHeight, dl.maxViewportDimensions[0]});
    limits.sample_mask = dl.framebufferColorSampleCounts & dl.framebufferDepthSampleCounts & dl.framebufferStencilSampleCounts;
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;
    vmaGetMemoryProperties(g_vk.allocator, &memory);
    uint64_t local = 0;
    for (uint32_t i = 0; i < memory->memoryHeapCount; ++i) {
        if (memory->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) local = std::max<uint64_t>(local, memory->memoryHeaps[i].size);
    }
    limits.max_bytes = local / 3; // the textures need the rest

    gfx::SceneQuality q = gfx::fit_scene_quality(requested, e.width, e.height, limits);
    for (; !q.direct(); q = gfx::lower_scene_quality(q)) {
        const uint32_t w = e.width * q.scale, h = e.height * q.scale;
        const VkImageUsageFlags color_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (q.samples == 1 ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u);
        if (create_texture_image(g_vk.scene_color, w, h, 1, g_vk.swapchain_format, color_usage, q.samples) &&
            create_texture_image(g_vk.scene_depth, w, h, 1, g_vk.depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, q.samples) &&
            (q.samples == 1 || q.scale == 1 ||
             create_texture_image(g_vk.scene_resolved, w, h, 1, g_vk.swapchain_format,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))) {
            break;
        }
        retire_texture_image(g_vk.scene_color);
        retire_texture_image(g_vk.scene_depth);
        retire_texture_image(g_vk.scene_resolved);
    }
    g_vk.scene = q;
    std::cout << "[Vulkan] Scene: " << q.samples << "x MSAA, " << q.scale << "x the window's resolution"
              << (q == requested ? "" : " (all this graphics card can hold)") << "\n" << std::flush;
}

void resolve_vulkan_scene() {
    if (!g_vk.frame_active || !g_vk.scene_open || g_vk.bound_fbo != 0) return;
    end_rendering_if_active();
    g_vk.scene_open = false; // from here on, frame buffer 0 is the main target
    g_vk.main_depth_stale = true;
    if (!g_vk.scene_cleared) return; // nothing was drawn
    ensure_postprocess_pipelines(g_vk.swapchain_format);

    const VkCommandBuffer cmd = g_vk.frames[g_vk.frame_idx].cmd;
    const MainTarget main = main_target();
    if (g_vk.scene.upscaler) return upscale_scene(main);
    VulkanTexture* scene = &g_vk.scene_color;
    if (g_vk.scene.samples > 1) {
        VkImageView resolved = main.view;
        if (g_vk.scene.scale > 1) {
            transition_texture(cmd, g_vk.scene_resolved, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            resolved = g_vk.scene_resolved.view;
            scene = &g_vk.scene_resolved;
        } else {
            begin_main_pass_target(main);
        }
        transition_texture(cmd, g_vk.scene_color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = g_vk.scene_color.view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        color.resolveImageView = resolved;
        color.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {g_vk.scene_color.width, g_vk.scene_color.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        vkCmdEndRendering(cmd);
    }
    if (g_vk.scene.scale > 1) {
        transition_texture(cmd, *scene, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        begin_main_pass_target(main);
        const float cb[4] = {static_cast<float>(g_vk.scene.scale), 0.0f, 0.0f, 0.0f};
        draw_pass({main.view, g_vk.main_extent}, g_vk.pp_scene_downscale_pipe, cb, sizeof(cb), scene, nullptr, nullptr, false);
    }
}

void apply_vulkan_ps2_post_process(const Ps2PostProcessParams& params) {
    if (g_vk.initialized && std::this_thread::get_id() == g_vk.render_thread) resolve_vulkan_scene();
    if (!params.enabled || !scene_pass_allowed() || std::this_thread::get_id() != g_vk.render_thread) return;
    if (!ensure_postprocess_targets() || !g_vk.pp_ps2_composite_pipe) return;

    if (!g_vk.main_cleared) ensure_rendering_begun();
    paint_content_bars(); // before the blur and the glow spread the picture
    end_rendering_if_active();
    const VkCommandBuffer cmd = g_vk.frames[g_vk.frame_idx].cmd;
    const MainTarget main = main_target();
    const uint32_t w = g_vk.main_extent.width;
    const uint32_t h = g_vk.main_extent.height;

    copy_main_to(cmd, main, g_vk.pp_scene_copy);
    if (!g_vk.pp_history_valid || params.reset_history) {
        copy_main_to(cmd, main, g_vk.pp_history);
        g_vk.pp_history_valid = true;
    }

    const float inv_w = 1.0f / static_cast<float>(w);
    const float inv_h = 1.0f / static_cast<float>(h);
    const float ps2_sub_u = 0.188f / 640.0f;
    const float ps2_sub_v = 0.188f / 448.0f;
    if (params.radiosity_intensity > 0.001f) {
        draw_quarter(g_vk.pp_ps2_radiosity_pipe, {inv_w, inv_h, ps2_sub_u, ps2_sub_v});
    } else if (g_vk.pp_quarter.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        transition_texture(cmd, g_vk.pp_quarter, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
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

    begin_main_pass_target(main);
    draw_pass({main.view, g_vk.main_extent}, g_vk.pp_ps2_composite_pipe, &cb, sizeof(cb),
              &g_vk.pp_scene_copy, &g_vk.pp_quarter, &g_vk.pp_history, false);

    // The processed frame is the next one's trails.
    copy_main_to(cmd, main, g_vk.pp_history);

    // The drops refract the processed scene, below the HUD.
    draw_rain_droplets();
}

void draw_frame_overlays() {
    draw_video();
    if (g_vk.loading_bar_active) {
        paint_content_bars();
        return;
    }
    draw_rain_droplets(); // when the PS2 pass did not run this frame
    draw_exposure();
    paint_content_bars();
    if (g_vk.pre_overlay_hook) g_vk.pre_overlay_hook();
    draw_menu_blur(lcs::ui_overlay::menu_backdrop_blur());
    if (lcs::ui_overlay::has_visible_overlay()) {
        ensure_rendering_begun();
        if (g_vk.rendering_active) {
            lcs::ui_overlay::render_vulkan(g_vk.frames[g_vk.frame_idx].cmd, g_vk.main_extent.width, g_vk.main_extent.height);
        }
    }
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

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
