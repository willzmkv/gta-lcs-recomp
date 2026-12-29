#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// What both renderers share about the 3D scene's own render target (anti-aliasing and render scale) and about a
// picture smaller than the window (the aspect setting).
namespace lcs::graphics::gfx {

// The scene is drawn at `scale` times the window's size with `samples` per pixel, then reduced to the window's
// size before the HUD. {1, 1}: straight into the window's image, with no target of its own. With an `upscaler` (3: FSR 3.1,
// 4: FSR 4.1) it is drawn smaller than the window instead, by the `quality` mode (fsr/motion.h), and those two are 1.
struct SceneQuality {
    uint32_t samples = 1;
    uint32_t scale = 1;
    uint32_t upscaler = 0;
    int quality = 0;
    bool operator==(const SceneQuality&) const = default;
    bool direct() const { return samples <= 1 && scale <= 1 && !upscaler; }
};

// The sample count and scale of the settings, as the renderers use them.
inline SceneQuality scene_quality_from_settings(int msaa, int scale, int upscaler = 0, int quality = 0) {
    SceneQuality q;
    if (upscaler == 3 || upscaler == 4) {
        q.upscaler = static_cast<uint32_t>(upscaler);
        q.quality = std::clamp(quality, 0, 4);
        return q;
    }
    q.samples = msaa >= 8 ? 8u : msaa >= 4 ? 4u : msaa >= 2 ? 2u : 1u;
    q.scale = static_cast<uint32_t>(std::clamp(scale, 1, 4));
    return q;
}

// Colour and depth, 4 bytes each per sample, plus the resolved picture when both options are on.
inline uint64_t scene_target_bytes(const SceneQuality& q, uint32_t width, uint32_t height) {
    const uint64_t pixels = uint64_t{width} * height * q.scale * q.scale;
    return pixels * (8ull * q.samples + (q.samples > 1 && q.scale > 1 ? 4ull : 0ull));
}

struct SceneLimits {
    uint32_t max_dimension = 16384;
    uint32_t sample_mask = 1;                // bit n set: n samples supported (1, 2, 4, 8)
    uint64_t max_bytes = UINT64_MAX;
};

// The closest quality the graphics card can hold: samples it does not support go down first, then the scale
// while the picture is too large, then the samples again.
inline SceneQuality fit_scene_quality(SceneQuality q, uint32_t width, uint32_t height, const SceneLimits& limits) {
    q.samples = std::max(1u, q.samples);
    q.scale = std::max(1u, q.scale);
    while (q.samples > 1 && !(limits.sample_mask & q.samples)) q.samples /= 2;
    while (q.scale > 1 && std::max(width, height) > limits.max_dimension / q.scale) --q.scale;
    while (!q.direct() && scene_target_bytes(q, width, height) > limits.max_bytes) {
        if (q.scale > 1) --q.scale;
        else q.samples /= 2;
    }
    return q;
}

// One step down, for when the memory could not be reserved.
inline SceneQuality lower_scene_quality(SceneQuality q) {
    if (q.scale > 1) --q.scale;
    else if (q.samples > 1) q.samples /= 2;
    return q;
}

// Full-screen pixel shader: every pixel is the average of its scale x scale block.
inline constexpr const char* kSceneDownscalePS = R"(
    cbuffer SceneDownscaleCB : register(b0) { float4 scale; };   // x: samples per axis
    Texture2D scene_tex : register(t0);
    struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
    float4 main(VSOut i) : SV_TARGET {
        int n = (int)scale.x;
        int2 origin = int2(i.pos.xy) * n;
        float4 sum = 0.0f;
        [loop] for (int y = 0; y < n; ++y)
            [loop] for (int x = 0; x < n; ++x)
                sum += scene_tex.Load(int3(origin + int2(x, y), 0));
        return sum / (float)(n * n);
    }
)";

// Exposure (graphics.exposure) of the finished picture: game and HUD, not the port's menus. 0..200 is half the light to
// twice; at 100 the pass does not run.
inline float exposure_from_setting(int setting) { return std::exp2(static_cast<float>(std::clamp(setting, 0, 200) - 100) / 100.0f); }

// t0 is the picture, exposure.x the light: a power of 1 / 2.2 of it on the values.
inline constexpr const char* kExposurePS = R"(
    cbuffer ExposureCB : register(b0) { float4 exposure; };
    Texture2D scene_tex : register(t0);
    struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
    float4 main(VSOut i) : SV_TARGET {
        float3 c = scene_tex.Load(int3(int2(i.pos.xy), 0)).rgb;
        return float4(saturate(c * pow(exposure.x, 1.0f / 2.2f)), 1.0f);
    }
)";

struct PixelRect {
    int32_t x = 0, y = 0, w = 0, h = 0;
    bool operator==(const PixelRect&) const = default;
};

// The aspect setting (0 = the window's own, 169 = 16:9, 219 = 21:9, 43 = 4:3) inside a window. Within 3% the
// picture fills the window: "21:9" monitors are 2.33 to 2.39, and nobody wants a two-pixel bar.
inline void fit_aspect(int setting, uint32_t win_w, uint32_t win_h, uint32_t& out_w, uint32_t& out_h) {
    out_w = std::max(1u, win_w);
    out_h = std::max(1u, win_h);
    const double target = setting == 169 ? 16.0 / 9.0 : setting == 219 ? 64.0 / 27.0 : setting == 43 ? 4.0 / 3.0 : 0.0;
    if (target <= 0.0) return;
    const double window = static_cast<double>(out_w) / out_h;
    if (std::abs(window / target - 1.0) < 0.03) return;
    if (window > target) out_w = std::max(1u, static_cast<uint32_t>(std::lround(out_h * target)));
    else out_h = std::max(1u, static_cast<uint32_t>(std::lround(out_w / target)));
}

// What the picture leaves of the window: the two bars to paint black (empty when it fills the window, give or
// take the pixel its size was rounded to).
inline std::array<PixelRect, 2> content_bars(uint32_t width, uint32_t height, const PixelRect& content) {
    std::array<PixelRect, 2> bars{};
    const int32_t w = static_cast<int32_t>(width), h = static_cast<int32_t>(height);
    if (content.w <= 0 || content.h <= 0) return bars;
    const int32_t right = content.x + content.w, bottom = content.y + content.h;
    if (content.x > 1 || w - right > 1) {
        bars[0] = {0, 0, std::clamp(content.x, 0, w), h};
        bars[1] = {std::clamp(right, 0, w), 0, std::max(0, w - right), h};
    } else if (content.y > 1 || h - bottom > 1) {
        bars[0] = {0, 0, w, std::clamp(content.y, 0, h)};
        bars[1] = {0, std::clamp(bottom, 0, h), w, std::max(0, h - bottom)};
    }
    return bars;
}

// The part of the window a save picture shows: the game's, without the bars.
inline PixelRect picture_rect(uint32_t width, uint32_t height, const PixelRect& content) {
    const auto bars = content_bars(width, height, content);
    PixelRect r{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};
    if (bars[0].w <= 0 && bars[1].w <= 0) return r;
    if (bars[0].h == r.h) {
        r.x = bars[0].w;
        r.w -= bars[0].w + bars[1].w;
    } else {
        r.y = bars[0].h;
        r.h -= bars[0].h + bars[1].h;
    }
    return r;
}

} // namespace lcs::graphics::gfx
