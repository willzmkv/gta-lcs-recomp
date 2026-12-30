#include "render_bridge.h"
#include "window.h"
#include "texture_pipeline.h"

#include "gfx_backend.h"

#include "core/perf_log.h"
#include "cpu/dynarmic_core.h"
#include "game/lcs_car_dents.h"
#include "game/lcs_distance.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <tuple>

#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__)
#define LCS_PVRTC_SSE2 1
#include <emmintrin.h>
#endif

namespace lcs::graphics {

namespace {

constexpr uint32_t kGLDepthBufferBit   = 0x00000100u;
constexpr uint32_t kGLStencilBufferBit = 0x00000400u;
constexpr uint32_t kGLColorBufferBit   = 0x00004000u;

constexpr uint32_t kGLArrayBuffer        = 0x8892u;
constexpr uint32_t kGLElementArrayBuffer = 0x8893u;
constexpr uint32_t kGLTexture0           = 0x84C0u;

constexpr uint32_t kGLRGBA               = 0x1908u;
constexpr uint32_t kGLRGB                = 0x1907u;
constexpr uint32_t kGLLuminanceAlpha     = 0x190Au;
constexpr uint32_t kGLLuminance          = 0x1909u;
constexpr uint32_t kGLAlpha              = 0x1906u;

size_t estimate_pixel_bytes(uint32_t format, uint32_t type) {
    size_t channels = 4;
    switch (format) {
        case kGLAlpha:
        case kGLLuminance:
        case 0x1903: // GL_RED
            channels = 1;
            break;
        case kGLLuminanceAlpha:
        case 0x8227: // GL_RG
            channels = 2;
            break;
        case kGLRGB:
            channels = 3;
            break;
        case kGLRGBA:
        default:
            channels = 4;
            break;
    }
    if (type == 0x8363 || type == 0x8033 || type == 0x8034) {
        // Packed 16-bit formats: UNSIGNED_SHORT_5_6_5 / 4_4_4_4 / 5_5_5_1
        return 2;
    }
    return channels;
}

uint8_t clamp_u8(int v) {
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}

// Set by RenderBridge::set_upload_filter for the texture the game is about to upload on this thread.
thread_local RenderBridge::UploadFilter t_upload_filter = RenderBridge::UploadFilter::None;

// The tyre tread atlas (tyres.pvr, 32x32 or 64x64) is two bands high, each ending in a light stripe
// with a hard edge, and every tyre polygon maps one whole band: the edge showed as a straight line
// on each polygon. Each band is blurred vertically (wrapping inside the band) and its first and
// last rows are cross-faded, so consecutive polygons meet on the same colour.
void smooth_tyre_bands(std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    if (w < 8 || h < 8 || rgba.size() < static_cast<size_t>(w) * h * 4u) return;
    const uint32_t band = h / 2;
    const int radius = static_cast<int>(band / 32);  // 32-row bands: 1 (keeps the tread pattern), 16-row: 0
    const uint32_t fade = std::max(2u, band / 4);
    std::vector<float> col(band), tmp(band);
    for (uint32_t b0 = 0; b0 + band <= h; b0 += band) {
        for (uint32_t x = 0; x < w; ++x) {
            for (uint32_t c = 0; c < 3; ++c) {
                for (uint32_t y = 0; y < band; ++y) col[y] = rgba[((static_cast<size_t>(b0) + y) * w + x) * 4u + c];
                for (uint32_t y = 0; y < band; ++y) {
                    float sum = 0.0f, wsum = 0.0f;
                    for (int k = -radius; k <= radius; ++k) {
                        const float wk = static_cast<float>(radius + 1 - std::abs(k));
                        sum += wk * col[(y + band + static_cast<uint32_t>(k + static_cast<int>(band))) % band];
                        wsum += wk;
                    }
                    tmp[y] = sum / wsum;
                }
                for (uint32_t k = 0; k < fade; ++k) {
                    const float avg = 0.5f * (tmp[k] + tmp[band - 1u - k]);
                    const float wgt = 1.0f - (static_cast<float>(k) + 0.5f) / static_cast<float>(fade);
                    tmp[k] += (avg - tmp[k]) * wgt;
                    tmp[band - 1u - k] += (avg - tmp[band - 1u - k]) * wgt;
                }
                for (uint32_t y = 0; y < band; ++y) {
                    rgba[((static_cast<size_t>(b0) + y) * w + x) * 4u + c] =
                        static_cast<uint8_t>(std::clamp(std::lround(tmp[y]), 0L, 255L));
                }
            }
        }
    }

    // Around the tyre: the texture is also four strips of w/4 columns, and every wheel mesh maps one
    // strip (tread, sidewall) per polygon from its right end to its left, so each polygon edge put
    // the strip's left end next to its right end. The end columns of each strip (w/32 per side)
    // become their mean and the next w/16 columns fade back: every edge meets the same colour.
    const uint32_t strip = w / 4;
    if (strip >= 4) {
        const uint32_t plateau = std::max(1u, strip / 8);
        const uint32_t fadec = std::max(2u, strip / 4);
        const std::vector<uint8_t> src(rgba);
        for (uint32_t b = 0; b + strip <= w; b += strip) {
            for (uint32_t y = 0; y < h; ++y) {
                for (uint32_t c = 0; c < 3; ++c) {
                    auto at = [&](uint32_t x) { return (static_cast<size_t>(y) * w + x) * 4u + c; };
                    float target = 0.0f;
                    for (uint32_t k = 0; k < plateau; ++k) target += src[at(b + k)] + src[at(b + strip - 1u - k)];
                    target /= 2.0f * static_cast<float>(plateau);
                    for (uint32_t k = 0; k < plateau + fadec && k < strip / 2; ++k) {
                        const float wgt = k < plateau ? 1.0f : 1.0f - (static_cast<float>(k - plateau) + 0.5f) / static_cast<float>(fadec);
                        for (const uint32_t x : {b + k, b + strip - 1u - k}) {
                            const float v = src[at(x)];
                            rgba[at(x)] = static_cast<uint8_t>(std::clamp(std::lround(v + (target - v) * wgt), 0L, 255L));
                        }
                    }
                }
            }
        }
    }
}

void unpack_rgb565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
    uint8_t r5 = static_cast<uint8_t>((c >> 11) & 0x1F);
    uint8_t g6 = static_cast<uint8_t>((c >> 5) & 0x3F);
    uint8_t b5 = static_cast<uint8_t>(c & 0x1F);
    r = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
    g = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
    b = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
}

void decode_etc1_rgba8(uint32_t width, uint32_t height, const uint8_t* src, std::vector<uint8_t>& out) {
    static constexpr int kEtc1Mod[8][4] = {
        { 2,   8,  -2,   -8},
        { 5,  17,  -5,  -17},
        { 9,  29,  -9,  -29},
        {13,  42, -13,  -42},
        {18,  60, -18,  -60},
        {24,  80, -24,  -80},
        {33, 106, -33, -106},
        {47, 183, -47, -183},
    };
    const uint32_t bw = (width + 3u) / 4u;
    const uint32_t bh = (height + 3u) / 4u;
    for (uint32_t by = 0; by < bh; by++) {
        for (uint32_t bx = 0; bx < bw; bx++) {
            const uint8_t* blk = src + (static_cast<size_t>(by) * bw + bx) * 8u;
            const bool diff = (blk[3] & 0x02u) != 0;
            const bool flip = (blk[3] & 0x01u) != 0;
            int r0, g0, b0, r1, g1, b1;
            if (diff) {
                auto s3 = [](int v) -> int { return (v & 4) ? (v - 8) : v; };
                int br = blk[0] >> 3;
                int bg = blk[1] >> 3;
                int bb = blk[2] >> 3;
                int dr = s3(blk[0] & 7);
                int dg = s3(blk[1] & 7);
                int db = s3(blk[2] & 7);
                r0 = (br << 3) | (br >> 2);
                g0 = (bg << 3) | (bg >> 2);
                b0 = (bb << 3) | (bb >> 2);
                int rr = std::clamp(br + dr, 0, 31);
                int gg = std::clamp(bg + dg, 0, 31);
                int bb2 = std::clamp(bb + db, 0, 31);
                r1 = (rr << 3) | (rr >> 2);
                g1 = (gg << 3) | (gg >> 2);
                b1 = (bb2 << 3) | (bb2 >> 2);
            } else {
                r0 = ((blk[0] >> 4) * 17);
                r1 = ((blk[0] & 0xF) * 17);
                g0 = ((blk[1] >> 4) * 17);
                g1 = ((blk[1] & 0xF) * 17);
                b0 = ((blk[2] >> 4) * 17);
                b1 = ((blk[2] & 0xF) * 17);
            }
            const int t0 = (blk[3] >> 5) & 7;
            const int t1 = (blk[3] >> 2) & 7;
            const uint16_t msb_bits = static_cast<uint16_t>((blk[4] << 8) | blk[5]);
            const uint16_t lsb_bits = static_cast<uint16_t>((blk[6] << 8) | blk[7]);
            for (uint32_t x = 0; x < 4; x++) {
                const uint32_t px = bx * 4 + x;
                if (px >= width) continue;
                for (uint32_t y = 0; y < 4; y++) {
                    const uint32_t py = by * 4 + y;
                    if (py >= height) continue;
                    const uint32_t p = x * 4 + y;
                    const uint32_t idx = (((msb_bits >> p) & 1u) << 1) | ((lsb_bits >> p) & 1u);
                    const bool second = flip ? (y >= 2) : (x >= 2);
                    const int delta = kEtc1Mod[second ? t1 : t0][idx];
                    const int br = second ? r1 : r0;
                    const int bg = second ? g1 : g0;
                    const int bb = second ? b1 : b0;
                    const size_t dst_off = (static_cast<size_t>(py) * width + px) * 4u;
                    out[dst_off + 0] = clamp_u8(br + delta);
                    out[dst_off + 1] = clamp_u8(bg + delta);
                    out[dst_off + 2] = clamp_u8(bb + delta);
                    out[dst_off + 3] = 255;
                }
            }
        }
    }
}

void decode_dxt_color_block(const uint8_t* blk, bool is_dxt1, uint8_t colors[4][4]) {
    uint16_t c0 = static_cast<uint16_t>(blk[0] | (blk[1] << 8));
    uint16_t c1 = static_cast<uint16_t>(blk[2] | (blk[3] << 8));
    unpack_rgb565(c0, colors[0][0], colors[0][1], colors[0][2]);
    colors[0][3] = 255;
    unpack_rgb565(c1, colors[1][0], colors[1][1], colors[1][2]);
    colors[1][3] = 255;
    if (!is_dxt1 || c0 > c1) {
        for (int c = 0; c < 3; c++) {
            colors[2][c] = static_cast<uint8_t>((2 * colors[0][c] + colors[1][c] + 1) / 3);
            colors[3][c] = static_cast<uint8_t>((colors[0][c] + 2 * colors[1][c] + 1) / 3);
        }
        colors[2][3] = 255;
        colors[3][3] = 255;
    } else {
        for (int c = 0; c < 3; c++) {
            colors[2][c] = static_cast<uint8_t>((colors[0][c] + colors[1][c]) / 2);
            colors[3][c] = 0;
        }
        colors[2][3] = 255;
        colors[3][3] = 0;
    }
}

bool decode_pvrtc_rgba8(uint32_t width, uint32_t height, bool is_2bpp, bool has_alpha,
                        int32_t image_size, const uint8_t* src, std::vector<uint8_t>& out);

bool decode_compressed_to_rgba8(uint32_t internal_format, uint32_t width, uint32_t height,
                                  int32_t image_size, const void* data, std::vector<uint8_t>& out) {
    if (!data || width == 0 || height == 0) return false;
    const uint8_t* src = static_cast<const uint8_t*>(data);
    const uint32_t bw = (width + 3u) / 4u;
    const uint32_t bh = (height + 3u) / 4u;
    if (internal_format >= 0x8C00 && internal_format <= 0x8C03) {
        const bool is_2bpp = (internal_format == 0x8C01 || internal_format == 0x8C03);
        const bool has_alpha = (internal_format == 0x8C02 || internal_format == 0x8C03);
        return decode_pvrtc_rgba8(width, height, is_2bpp, has_alpha, image_size, src, out);
    }

    out.assign(static_cast<size_t>(width) * height * 4u, 255);

    if (internal_format == 0x8D64) { // GL_ETC1_RGB8_OES
        const size_t need = static_cast<size_t>(bw) * bh * 8u;
        if (image_size > 0 && static_cast<size_t>(image_size) < need) return false;
        decode_etc1_rgba8(width, height, src, out);
        return true;
    }

    if (internal_format == 0x83F0 || internal_format == 0x83F1) { // GL_COMPRESSED_RGB/RGBA_S3TC_DXT1_EXT
        const size_t need = static_cast<size_t>(bw) * bh * 8u;
        if (image_size > 0 && static_cast<size_t>(image_size) < need) return false;
        const bool alpha_1bit = (internal_format == 0x83F1);
        for (uint32_t by = 0; by < bh; by++) {
            for (uint32_t bx = 0; bx < bw; bx++) {
                const uint8_t* blk = src + (static_cast<size_t>(by) * bw + bx) * 8u;
                uint8_t pal[4][4];
                decode_dxt_color_block(blk, true, pal);
                uint32_t bits = static_cast<uint32_t>(blk[4]) |
                                (static_cast<uint32_t>(blk[5]) << 8) |
                                (static_cast<uint32_t>(blk[6]) << 16) |
                                (static_cast<uint32_t>(blk[7]) << 24);
                for (uint32_t y = 0; y < 4; y++) {
                    uint32_t py = by * 4 + y;
                    for (uint32_t x = 0; x < 4; x++) {
                        uint32_t px = bx * 4 + x;
                        uint32_t ci = (bits >> ((y * 4 + x) * 2)) & 3u;
                        if (px < width && py < height) {
                            size_t dst_off = (static_cast<size_t>(py) * width + px) * 4u;
                            out[dst_off + 0] = pal[ci][0];
                            out[dst_off + 1] = pal[ci][1];
                            out[dst_off + 2] = pal[ci][2];
                            out[dst_off + 3] = alpha_1bit ? pal[ci][3] : 255;
                        }
                    }
                }
            }
        }
        return true;
    }

    if (internal_format == 0x83F2 || internal_format == 0x83F3) { // GL_COMPRESSED_RGBA_S3TC_DXT3/DXT5_EXT
        const size_t need = static_cast<size_t>(bw) * bh * 16u;
        if (image_size > 0 && static_cast<size_t>(image_size) < need) return false;
        const bool is_dxt5 = (internal_format == 0x83F3);
        for (uint32_t by = 0; by < bh; by++) {
            for (uint32_t bx = 0; bx < bw; bx++) {
                const uint8_t* ablk = src + (static_cast<size_t>(by) * bw + bx) * 16u;
                const uint8_t* cblk = ablk + 8;
                uint8_t pal[4][4];
                decode_dxt_color_block(cblk, false, pal);
                uint32_t cbits = static_cast<uint32_t>(cblk[4]) |
                                 (static_cast<uint32_t>(cblk[5]) << 8) |
                                 (static_cast<uint32_t>(cblk[6]) << 16) |
                                 (static_cast<uint32_t>(cblk[7]) << 24);
                uint8_t a_pal[8]{};
                uint64_t abits = 0;
                if (is_dxt5) {
                    a_pal[0] = ablk[0];
                    a_pal[1] = ablk[1];
                    if (a_pal[0] > a_pal[1]) {
                        for (int i = 1; i <= 6; i++)
                            a_pal[i + 1] = static_cast<uint8_t>(((7 - i) * a_pal[0] + i * a_pal[1] + 3) / 7);
                    } else {
                        for (int i = 1; i <= 4; i++)
                            a_pal[i + 1] = static_cast<uint8_t>(((5 - i) * a_pal[0] + i * a_pal[1] + 2) / 5);
                        a_pal[6] = 0;
                        a_pal[7] = 255;
                    }
                    for (int b = 0; b < 6; b++) {
                        abits |= static_cast<uint64_t>(ablk[2 + b]) << (b * 8);
                    }
                }
                for (uint32_t y = 0; y < 4; y++) {
                    uint32_t py = by * 4 + y;
                    for (uint32_t x = 0; x < 4; x++) {
                        uint32_t px = bx * 4 + x;
                        uint32_t p = y * 4 + x;
                        uint32_t ci = (cbits >> (p * 2)) & 3u;
                        uint8_t a = 255;
                        if (is_dxt5) {
                            a = a_pal[(abits >> (p * 3)) & 7u];
                        } else {
                            uint16_t row_a = static_cast<uint16_t>(ablk[y * 2] | (ablk[y * 2 + 1] << 8));
                            a = static_cast<uint8_t>(((row_a >> (x * 4)) & 0xFu) * 17u);
                        }
                        if (px < width && py < height) {
                            size_t dst_off = (static_cast<size_t>(py) * width + px) * 4u;
                            out[dst_off + 0] = pal[ci][0];
                            out[dst_off + 1] = pal[ci][1];
                            out[dst_off + 2] = pal[ci][2];
                            out[dst_off + 3] = a;
                        }
                    }
                }
            }
        }
        return true;
    }

    return false;
}

uint8_t expand_n_to_8(uint32_t v, int bits) {
    if (bits == 5) return static_cast<uint8_t>((v << 3) | (v >> 2));
    if (bits == 4) return static_cast<uint8_t>((v << 4) | v);
    if (bits == 3) return static_cast<uint8_t>((v << 5) | (v << 2) | (v >> 1));
    return static_cast<uint8_t>(v);
}

uint32_t pvrtc_twiddle(uint32_t x, uint32_t y, uint32_t nx, uint32_t ny) {
    const uint32_t min_dim = std::min(nx, ny);
    const uint32_t max_val = (ny == min_dim) ? x : y;
    uint32_t twiddled = 0;
    uint32_t src_bit = 1;
    uint32_t dst_bit = 1;
    uint32_t shifts = 0;
    while (src_bit < min_dim) {
        if (y & src_bit) twiddled |= dst_bit;
        dst_bit <<= 1;
        if (x & src_bit) twiddled |= dst_bit;
        dst_bit <<= 1;
        src_bit <<= 1;
        shifts++;
    }
    twiddled |= ((max_val >> shifts) << (2u * shifts));
    return twiddled;
}

struct PvrtcColor {
    uint8_t r, g, b, a;
};

void decode_pvrtc_colors(uint32_t color_word, PvrtcColor& out_a, PvrtcColor& out_b, bool& out_mod_mode) {
    out_mod_mode = (color_word & 1u) != 0;
    if (color_word & (1u << 15)) {
        out_a = {
            expand_n_to_8((color_word >> 10) & 0x1Fu, 5),
            expand_n_to_8((color_word >> 5) & 0x1Fu, 5),
            expand_n_to_8((color_word >> 1) & 0x0Fu, 4),
            255
        };
    } else {
        out_a = {
            expand_n_to_8((color_word >> 8) & 0x0Fu, 4),
            expand_n_to_8((color_word >> 4) & 0x0Fu, 4),
            expand_n_to_8((color_word >> 1) & 0x07u, 3),
            expand_n_to_8((color_word >> 12) & 0x07u, 3)
        };
    }

    if (color_word & (1u << 31)) {
        out_b = {
            expand_n_to_8((color_word >> 26) & 0x1Fu, 5),
            expand_n_to_8((color_word >> 21) & 0x1Fu, 5),
            expand_n_to_8((color_word >> 16) & 0x1Fu, 5),
            255
        };
    } else {
        out_b = {
            expand_n_to_8((color_word >> 24) & 0x0Fu, 4),
            expand_n_to_8((color_word >> 20) & 0x0Fu, 4),
            expand_n_to_8((color_word >> 16) & 0x0Fu, 4),
            expand_n_to_8((color_word >> 28) & 0x07u, 3)
        };
    }
}

bool decode_pvrtc_rgba8_reference(uint32_t width, uint32_t height, bool is_2bpp, bool has_alpha,
                                  int32_t image_size, const uint8_t* src, std::vector<uint8_t>& out) {
    const uint32_t word_w = is_2bpp ? 8u : 4u;
    const uint32_t word_h = 4u;
    const uint32_t nx = std::max(2u, (width + word_w - 1u) / word_w);
    const uint32_t ny = std::max(2u, (height + word_h - 1u) / word_h);
    const size_t need = static_cast<size_t>(nx) * ny * 8u;
    if (image_size > 0 && static_cast<size_t>(image_size) < need) return false;

    struct WordInfo {
        uint32_t mod_data;
        PvrtcColor a;
        PvrtcColor b;
        bool mod_mode;
    };
    std::vector<WordInfo> words(static_cast<size_t>(nx) * ny);
    for (uint32_t wy = 0; wy < ny; ++wy) {
        for (uint32_t wx = 0; wx < nx; ++wx) {
            const uint32_t tw = pvrtc_twiddle(wx, wy, nx, ny);
            const uint8_t* p = src + static_cast<size_t>(tw) * 8u;
            const uint32_t mod_w = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                                   (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
            const uint32_t col_w = static_cast<uint32_t>(p[4]) | (static_cast<uint32_t>(p[5]) << 8) |
                                   (static_cast<uint32_t>(p[6]) << 16) | (static_cast<uint32_t>(p[7]) << 24);
            auto& wi = words[static_cast<size_t>(wy) * nx + wx];
            wi.mod_data = mod_w;
            decode_pvrtc_colors(col_w, wi.a, wi.b, wi.mod_mode);
        }
    }

    auto read_2bpp_weight = [&](uint32_t px, uint32_t py) -> int {
        const uint32_t gx = px % (nx * word_w);
        const uint32_t gy = py % (ny * word_h);
        const uint32_t bx = gx / word_w;
        const uint32_t by = gy / word_h;
        const uint32_t lx = gx % word_w;
        const uint32_t ly = gy % word_h;
        const auto& wi = words[static_cast<size_t>(by) * nx + bx];
        if (!wi.mod_mode) {
            return ((wi.mod_data >> (ly * 8u + lx)) & 1u) ? 8 : 0;
        }
        static constexpr int kRep[4] = {0, 3, 5, 8};
        const uint32_t idx = ly * 4u + (lx >> 1);
        return kRep[(wi.mod_data >> (idx * 2u)) & 3u];
    };

    out.resize(static_cast<size_t>(width) * height * 4u);
    uint8_t* dst_base = out.data();
    const uint32_t grid_w = nx * word_w;
    const uint32_t grid_h = ny * word_h;
    const uint32_t area_shift = is_2bpp ? 5u : 4u; // word_w*word_h is always 32 (2bpp) or 16 (4bpp)
    const uint32_t nx_mask = (nx & (nx - 1u)) == 0u ? (nx - 1u) : 0u;
    const uint32_t ny_mask = (ny & (ny - 1u)) == 0u ? (ny - 1u) : 0u;
    const uint32_t gw_mask = (grid_w & (grid_w - 1u)) == 0u ? (grid_w - 1u) : 0u;
    const uint32_t gh_mask = (grid_h & (grid_h - 1u)) == 0u ? (grid_h - 1u) : 0u;
    auto wrap_nx = [nx, nx_mask](uint32_t v) -> uint32_t { return nx_mask ? (v & nx_mask) : (v % nx); };
    auto wrap_ny = [ny, ny_mask](uint32_t v) -> uint32_t { return ny_mask ? (v & ny_mask) : (v % ny); };
    auto wrap_gw = [grid_w, gw_mask](uint32_t v) -> uint32_t { return gw_mask ? (v & gw_mask) : (v % grid_w); };
    auto wrap_gh = [grid_h, gh_mask](uint32_t v) -> uint32_t { return gh_mask ? (v & gh_mask) : (v % grid_h); };

    for (uint32_t py = 0; py < height; ++py) {
        const uint32_t by = py >> 2;
        const uint32_t ly = py & 3u;
        const uint32_t wy0 = (ly < 2u) ? wrap_ny(by + ny - 1u) : by;
        const uint32_t wy1 = (ly < 2u) ? by : wrap_ny(by + 1u);
        const uint32_t fy = (ly < 2u) ? (ly + 2u) : (ly - 2u);
        const uint32_t w_top = 4u - fy;
        const uint32_t w_bot = fy;
        const WordInfo* row0 = words.data() + static_cast<size_t>(wy0) * nx;
        const WordInfo* row1 = words.data() + static_cast<size_t>(wy1) * nx;
        const WordInfo* cur_row = words.data() + static_cast<size_t>(by) * nx;
        uint8_t* dst = dst_base + static_cast<size_t>(py) * width * 4u;

        for (uint32_t px = 0; px < width; ++px, dst += 4) {
            const uint32_t bx = is_2bpp ? (px >> 3) : (px >> 2);
            const uint32_t lx = is_2bpp ? (px & 7u) : (px & 3u);
            const uint32_t wx0 = (lx < (word_w >> 1)) ? wrap_nx(bx + nx - 1u) : bx;
            const uint32_t wx1 = (lx < (word_w >> 1)) ? bx : wrap_nx(bx + 1u);
            const uint32_t fx = (lx < (word_w >> 1)) ? (lx + (word_w >> 1)) : (lx - (word_w >> 1));

            const WordInfo& c00 = row0[wx0];
            const WordInfo& c10 = row0[wx1];
            const WordInfo& c01 = row1[wx0];
            const WordInfo& c11 = row1[wx1];

            const uint32_t w00 = (word_w - fx) * w_top;
            const uint32_t w10 = fx * w_top;
            const uint32_t w01 = (word_w - fx) * w_bot;
            const uint32_t w11 = fx * w_bot;

            const uint32_t ra = (w00 * c00.a.r + w10 * c10.a.r + w01 * c01.a.r + w11 * c11.a.r) >> area_shift;
            const uint32_t ga = (w00 * c00.a.g + w10 * c10.a.g + w01 * c01.a.g + w11 * c11.a.g) >> area_shift;
            const uint32_t ba = (w00 * c00.a.b + w10 * c10.a.b + w01 * c01.a.b + w11 * c11.a.b) >> area_shift;
            const uint32_t rb = (w00 * c00.b.r + w10 * c10.b.r + w01 * c01.b.r + w11 * c11.b.r) >> area_shift;
            const uint32_t gb = (w00 * c00.b.g + w10 * c10.b.g + w01 * c01.b.g + w11 * c11.b.g) >> area_shift;
            const uint32_t bb = (w00 * c00.b.b + w10 * c10.b.b + w01 * c01.b.b + w11 * c11.b.b) >> area_shift;

            const WordInfo& cur = cur_row[bx];
            int mod_w = 0;
            bool punch = false;

            if (!is_2bpp) {
                const uint32_t mv = (cur.mod_data >> ((ly * 4u + lx) * 2u)) & 3u;
                if (!cur.mod_mode) {
                    static constexpr int kW4[4] = {0, 3, 5, 8};
                    mod_w = kW4[mv];
                } else {
                    static constexpr int kW4P[4] = {0, 4, 4, 8};
                    mod_w = kW4P[mv];
                    punch = (mv == 2);
                }
            } else {
                if (!cur.mod_mode) {
                    mod_w = ((cur.mod_data >> (ly * 8u + lx)) & 1u) ? 8 : 0;
                } else if (((lx ^ ly) & 1u) == 0u) {
                    static constexpr int kW2[4] = {0, 3, 5, 8};
                    const uint32_t idx = ly * 4u + (lx >> 1);
                    mod_w = kW2[(cur.mod_data >> (idx * 2u)) & 3u];
                } else {
                    const uint32_t xl = wrap_gw(px + grid_w - 1u);
                    const uint32_t xr = wrap_gw(px + 1u);
                    const uint32_t yu = wrap_gh(py + grid_h - 1u);
                    const uint32_t yd = wrap_gh(py + 1u);
                    mod_w = (read_2bpp_weight(xl, py) + read_2bpp_weight(xr, py) +
                             read_2bpp_weight(px, yu) + read_2bpp_weight(px, yd) + 2) >> 2;
                }
            }

            const uint32_t inv = 8u - static_cast<uint32_t>(mod_w);
            const uint32_t mw = static_cast<uint32_t>(mod_w);
            dst[0] = static_cast<uint8_t>((ra * inv + rb * mw) >> 3);
            dst[1] = static_cast<uint8_t>((ga * inv + gb * mw) >> 3);
            dst[2] = static_cast<uint8_t>((ba * inv + bb * mw) >> 3);
            if (!has_alpha) {
                dst[3] = 255;
            } else if (punch) {
                dst[3] = 0;
            } else {
                const uint32_t aa = (w00 * c00.a.a + w10 * c10.a.a + w01 * c01.a.a + w11 * c11.a.a) >> area_shift;
                const uint32_t ab = (w00 * c00.b.a + w10 * c10.b.a + w01 * c01.b.a + w11 * c11.b.a) >> area_shift;
                dst[3] = static_cast<uint8_t>((aa * inv + ab * mw) >> 3);
            }
        }
    }
    return true;
}

#if defined(LCS_PVRTC_SSE2)
// PVRTC 4bpp with the same output as decode_pvrtc_rgba8_reference, several times faster (the decode is what a
// draw waits for when it needs a texture streamed in that same frame). A pixel's A and B colours are the
// bilinear blend of its four nearest words' colours, and that blend is separable: each pixel row first blends
// its two word rows (V = w_top*row0 + w_bot*row1, per word column), then each pixel blends two of those
// ((4-fx)*V[x0] + fx*V[x1]: the reference's four-weight sum regrouped, exact in integers). A's and B's RGBA sit
// in the eight 16-bit lanes of one SSE2 register (at most 4*4*255 = 4080 before the shift).
bool decode_pvrtc4_rgba8_sse2(uint32_t width, uint32_t height, bool has_alpha, const uint8_t* src,
                              uint32_t nx, uint32_t ny, std::vector<uint8_t>& out) {
    const size_t nwords = static_cast<size_t>(nx) * ny;
    std::vector<uint16_t> colors(nwords * 8u);  // per word: A.rgba, B.rgba
    std::vector<uint32_t> mods(nwords);
    std::vector<uint8_t> punch_modes(nwords);
    for (uint32_t wy = 0; wy < ny; ++wy) {
        for (uint32_t wx = 0; wx < nx; ++wx) {
            const uint8_t* p = src + static_cast<size_t>(pvrtc_twiddle(wx, wy, nx, ny)) * 8u;
            const uint32_t mod_w = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                                   (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
            const uint32_t col_w = static_cast<uint32_t>(p[4]) | (static_cast<uint32_t>(p[5]) << 8) |
                                   (static_cast<uint32_t>(p[6]) << 16) | (static_cast<uint32_t>(p[7]) << 24);
            PvrtcColor a{}, b{};
            bool mode = false;
            decode_pvrtc_colors(col_w, a, b, mode);
            const size_t i = static_cast<size_t>(wy) * nx + wx;
            uint16_t* c = &colors[i * 8u];
            c[0] = a.r; c[1] = a.g; c[2] = a.b; c[3] = a.a;
            c[4] = b.r; c[5] = b.g; c[6] = b.b; c[7] = b.a;
            mods[i] = mod_w;
            punch_modes[i] = mode ? 1u : 0u;
        }
    }

    // Modulation by mode*4 + the pixel's 2-bit value: A's lanes (0-3) get 8 - w, B's lanes (4-7) get w
    static constexpr int16_t kModW[8] = {0, 3, 5, 8, 0, 4, 4, 8};
    __m128i mod_vec[8];
    for (int i = 0; i < 8; ++i) {
        const int16_t w = kModW[i];
        const int16_t iw = static_cast<int16_t>(8 - w);
        mod_vec[i] = _mm_set_epi16(w, w, w, w, iw, iw, iw, iw);
    }
    // Horizontal weights by the pixel's column in its word: fx = lx + 2 for lx < 2, lx - 2 after
    __m128i w_left[4], w_right[4];
    for (uint32_t lx = 0; lx < 4u; ++lx) {
        const int16_t fx = static_cast<int16_t>(lx < 2u ? lx + 2u : lx - 2u);
        w_left[lx] = _mm_set1_epi16(static_cast<int16_t>(4 - fx));
        w_right[lx] = _mm_set1_epi16(fx);
    }

    out.resize(static_cast<size_t>(width) * height * 4u);
    std::vector<uint16_t> vrow(static_cast<size_t>(nx) * 8u);
    for (uint32_t py = 0; py < height; ++py) {
        const uint32_t by = py >> 2;
        const uint32_t ly = py & 3u;
        const uint32_t wy0 = (ly < 2u) ? (by == 0 ? ny - 1u : by - 1u) : by;
        const uint32_t wy1 = (ly < 2u) ? by : (by + 1u == ny ? 0u : by + 1u);
        const int16_t fy = static_cast<int16_t>(ly < 2u ? ly + 2u : ly - 2u);
        const __m128i w_top = _mm_set1_epi16(static_cast<int16_t>(4 - fy));
        const __m128i w_bot = _mm_set1_epi16(fy);
        const uint16_t* row0 = &colors[static_cast<size_t>(wy0) * nx * 8u];
        const uint16_t* row1 = &colors[static_cast<size_t>(wy1) * nx * 8u];
        for (uint32_t x = 0; x < nx; ++x) {
            const __m128i c0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row0 + x * 8u));
            const __m128i c1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row1 + x * 8u));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(&vrow[x * 8u]),
                             _mm_add_epi16(_mm_mullo_epi16(c0, w_top), _mm_mullo_epi16(c1, w_bot)));
        }
        const uint32_t* mod_row = &mods[static_cast<size_t>(by) * nx];
        const uint8_t* mode_row = &punch_modes[static_cast<size_t>(by) * nx];
        uint8_t* dst = out.data() + static_cast<size_t>(py) * width * 4u;
        for (uint32_t px = 0; px < width; ++px) {
            const uint32_t bx = px >> 2;
            const uint32_t lx = px & 3u;
            const uint32_t wx0 = (lx < 2u) ? (bx == 0 ? nx - 1u : bx - 1u) : bx;
            const uint32_t wx1 = (lx < 2u) ? bx : (bx + 1u == nx ? 0u : bx + 1u);
            const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&vrow[wx0 * 8u]));
            const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&vrow[wx1 * 8u]));
            const __m128i ab = _mm_srli_epi16(
                _mm_add_epi16(_mm_mullo_epi16(v0, w_left[lx]), _mm_mullo_epi16(v1, w_right[lx])), 4);
            const uint32_t mv = (mod_row[bx] >> ((ly * 4u + lx) * 2u)) & 3u;
            const uint32_t mode = mode_row[bx];
            const __m128i q = _mm_mullo_epi16(ab, mod_vec[mode * 4u + mv]);
            const __m128i mixed = _mm_srli_epi16(_mm_add_epi16(q, _mm_srli_si128(q, 8)), 3);
            uint32_t rgba = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(mixed, mixed)));
            if (!has_alpha) {
                rgba |= 0xFF000000u;
            } else if (mode && mv == 2u) {
                rgba &= 0x00FFFFFFu;  // punch-through
            }
            std::memcpy(dst + static_cast<size_t>(px) * 4u, &rgba, 4u);
        }
    }
    return true;
}
#endif

bool decode_pvrtc_rgba8(uint32_t width, uint32_t height, bool is_2bpp, bool has_alpha,
                        int32_t image_size, const uint8_t* src, std::vector<uint8_t>& out) {
#if defined(LCS_PVRTC_SSE2)
    // LCS_PVRTC_FAST=0: the reference decoder only (A/B). LCS_DIAG_PVRTC_VERIFY=1: every 4bpp texture is decoded
    // both ways and any difference is reported.
    static const bool s_fast = [] {
        const char* e = std::getenv("LCS_PVRTC_FAST");
        return !(e && *e == '0');
    }();
    static const bool s_verify = std::getenv("LCS_DIAG_PVRTC_VERIFY") != nullptr;
    if (!is_2bpp && s_fast) {
        const uint32_t nx = std::max(2u, (width + 3u) / 4u);
        const uint32_t ny = std::max(2u, (height + 3u) / 4u);
        if (image_size > 0 && static_cast<size_t>(image_size) < static_cast<size_t>(nx) * ny * 8u) return false;
        if (!decode_pvrtc4_rgba8_sse2(width, height, has_alpha, src, nx, ny, out)) return false;
        if (s_verify) {
            static std::atomic<uint64_t> s_checked{0}, s_mismatched{0};
            std::vector<uint8_t> ref;
            decode_pvrtc_rgba8_reference(width, height, false, has_alpha, image_size, src, ref);
            const bool same = (ref == out);
            const uint64_t checked = s_checked.fetch_add(1, std::memory_order_relaxed) + 1;
            const uint64_t mismatched = s_mismatched.fetch_add(same ? 0u : 1u, std::memory_order_relaxed) + (same ? 0u : 1u);
            if (!same) {
                size_t i = 0;
                while (i < ref.size() && i < out.size() && ref[i] == out[i]) ++i;
                std::cout << "[PVRTC verify] MISMATCH " << width << "x" << height << (has_alpha ? " rgba" : " rgb")
                          << " at byte " << i << " (pixel " << (i / 4) << "): ref="
                          << (i < ref.size() ? int(ref[i]) : -1) << " fast=" << (i < out.size() ? int(out[i]) : -1)
                          << "\n" << std::flush;
            }
            if (!same || checked % 500 == 0) {
                std::cout << "[PVRTC verify] checked=" << checked << " mismatched=" << mismatched << "\n" << std::flush;
            }
        }
        return true;
    }
#endif
    return decode_pvrtc_rgba8_reference(width, height, is_2bpp, has_alpha, image_size, src, out);
}

// GL_NEAREST_MIPMAP_NEAREST .. GL_LINEAR_MIPMAP_LINEAR: the game samples this texture's mip
// chain (uploadPVRTexture and lglCreateTexture2D set the filter before uploading level 0).
// LCS_MIPMAPS=0 keeps every texture at one level (A/B).
bool wants_mip_chain(uint32_t min_filter) {
    static const bool s_enabled = [] {
        const char* e = std::getenv("LCS_MIPMAPS");
        return !(e && *e == '0');
    }();
    return s_enabled && min_filter >= 0x2700u && min_filter <= 0x2703u;
}

} // namespace

RenderBridge& RenderBridge::instance() {
    static RenderBridge s_instance;
    return s_instance;
}

RenderBridge::RenderBridge() {
    m_vaos.resize(1);
    m_vaos[0].valid = true;
    m_vaos[0].gen = 1;
    m_active_attribs = &m_vaos[0].attribs;
    for (int i = 0; i < 16; i++) {
        m_default_attribs[i][0] = 0.0f;
        m_default_attribs[i][1] = 0.0f;
        m_default_attribs[i][2] = 0.0f;
        m_default_attribs[i][3] = 1.0f;
    }
}
RenderBridge::~RenderBridge() = default;

bool RenderBridge::initialize(RenderBackend backend, void* native_window, uint32_t width, uint32_t height) {
    m_backend = backend;
    m_width = std::max(1u, width);
    m_height = std::max(1u, height);
    m_guest_width = m_width;
    m_guest_height = m_height;
    m_viewport[0] = 0;
    m_viewport[1] = 0;
    m_viewport[2] = static_cast<int32_t>(m_width);
    m_viewport[3] = static_cast<int32_t>(m_height);
    m_scissor[0] = 0;
    m_scissor[1] = 0;
    m_scissor[2] = static_cast<int32_t>(m_width);
    m_scissor[3] = static_cast<int32_t>(m_height);
    m_has_window = (native_window != nullptr);

#if defined(LCS_HAS_GPU_BACKEND)
    if (gfx::backend_available(backend)) gfx::select_backend(backend);
    if (backend == gfx::active_backend() && native_window != nullptr) {
        if (!gfx::init_device(native_window, m_width, m_height)) {
            std::cerr << "[RenderBridge] " << gfx::backend_name(backend) << " device initialization failed.\n";
            return false;
        }
        TexturePipeline::instance().start(decode_compressed_to_rgba8);
    }
#else
    (void)native_window;
#endif

    m_initialized = true;
    std::cout << "[RenderBridge] Abstract GPU render bridge initialized ("
              << gfx::backend_name(backend)
              << ", " << (m_has_window ? "windowed" : "headless") << ", "
              << m_width << "x" << m_height << ").\n";
    return true;
}

void RenderBridge::shutdown() {
#if defined(LCS_HAS_GPU_BACKEND)
    // Workers may be creating GPU resources: stop them before the device goes away.
    TexturePipeline::instance().stop();
    gfx::shutdown();
#endif
    m_initialized = false;
}

void RenderBridge::wait_for_present_slot() {
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::wait_frame_latency();
    }
#endif
}

void RenderBridge::begin_frame() {
    {
        std::lock_guard<std::mutex> lock(m_ps2_mutex);
        m_ps2_applied_this_frame = false;
    }
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::begin_frame();
    }
#endif
}

static std::atomic<uint64_t> g_tmp_pvr_calls{0}, g_tmp_pvr_px{0}, g_tmp_pvr_dec_ns{0}, g_tmp_pvr_d3d_ns{0}, g_tmp_pvr_pump_ns{0}, g_tmp_pvr_tot_ns{0};
static std::atomic<uint64_t> g_tmp_gltex_calls{0}, g_tmp_gltex_d3d_ns{0}, g_tmp_gltex_tot_ns{0};

void RenderBridge::end_frame_and_present() {
    lcs::perf::frame_presented(gfx::backend_name(m_backend), m_width, m_height);
    static const bool s_tex_audit = (std::getenv("LCS_DIAG_AUDIT") != nullptr);
    if (s_tex_audit) {
        const uint64_t pc = g_tmp_pvr_calls.exchange(0, std::memory_order_relaxed);
        const uint64_t ppx = g_tmp_pvr_px.exchange(0, std::memory_order_relaxed);
        const uint64_t pdc = g_tmp_pvr_dec_ns.exchange(0, std::memory_order_relaxed);
        const uint64_t pd3 = g_tmp_pvr_d3d_ns.exchange(0, std::memory_order_relaxed);
        const uint64_t ppm = g_tmp_pvr_pump_ns.exchange(0, std::memory_order_relaxed);
        const uint64_t ptt = g_tmp_pvr_tot_ns.exchange(0, std::memory_order_relaxed);
        const uint64_t gc = g_tmp_gltex_calls.exchange(0, std::memory_order_relaxed);
        const uint64_t gd3 = g_tmp_gltex_d3d_ns.exchange(0, std::memory_order_relaxed);
        const uint64_t gtt = g_tmp_gltex_tot_ns.exchange(0, std::memory_order_relaxed);
        const double pm = static_cast<double>(ptt) / 1e6;
        const double gm = static_cast<double>(gtt) / 1e6;
        if (pm > 1.5 || gm > 1.5 || (pc > 0 && (m_frame_count % 240) == 0)) {
            std::cout << "  [TMP_TEX_DECODE] f=" << m_frame_count
                      << " pvr(n=" << pc << " px=" << ppx
                      << " dec=" << (static_cast<double>(pdc) / 1e6)
                      << " d3dPrep=" << (static_cast<double>(pd3) / 1e6)
                      << " pump=" << (static_cast<double>(ppm) / 1e6)
                      << " tot=" << pm << ")"
                      << " glTex(n=" << gc
                      << " d3dPrep=" << (static_cast<double>(gd3) / 1e6)
                      << " tot=" << gm << ")\n" << std::flush;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_ps2_mutex);
        m_ps2_applied_this_frame = false;
    }
    m_chars_in_view_last = m_chars_in_view;
    m_chars_in_view = 0;
    m_frame_count++;
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        uint32_t sync = m_vsync_enabled ? 1u : 0u;
        gfx::end_frame_and_present(sync);
    }
#endif
}

void RenderBridge::compute_guest_transform(float& out_scale, float& out_off_x, float& out_off_y,
                                           float& out_fit_w, float& out_fit_h) const {
    if (m_guest_width > 0 && m_guest_height > 0 && m_width > 0 && m_height > 0) {
        const float sx = static_cast<float>(m_width) / static_cast<float>(m_guest_width);
        const float sy = static_cast<float>(m_height) / static_cast<float>(m_guest_height);
        out_scale = std::min(sx, sy);
        out_fit_w = static_cast<float>(m_guest_width) * out_scale;
        out_fit_h = static_cast<float>(m_guest_height) * out_scale;
        out_off_x = (static_cast<float>(m_width) - out_fit_w) * 0.5f;
        out_off_y = (static_cast<float>(m_height) - out_fit_h) * 0.5f;
    } else {
        out_scale = 1.0f;
        out_off_x = 0.0f;
        out_off_y = 0.0f;
        out_fit_w = static_cast<float>(m_width);
        out_fit_h = static_cast<float>(m_height);
    }
}

void RenderBridge::get_content_rect(float& out_x, float& out_y, float& out_w, float& out_h) const {
    float scale = 1.0f;
    compute_guest_transform(scale, out_x, out_y, out_w, out_h);
}

void RenderBridge::set_guest_dimensions(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) return;
    m_guest_width = width;
    m_guest_height = height;
    gl_viewport(0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height));
    gl_scissor(0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height));
    publish_content_rect();
}

void RenderBridge::publish_content_rect() {
#if defined(LCS_HAS_GPU_BACKEND)
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    get_content_rect(x, y, w, h);
    const auto px = [](float v) { return static_cast<int32_t>(std::lround(v)); };
    gfx::set_content_rect(px(x), px(y), px(x + w) - px(x), px(y + h) - px(y));
#endif
}

void RenderBridge::set_surface_dimensions(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) return;
    if (width == m_width && height == m_height) return;
    m_width = width;
    m_height = height;
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::resize_swapchain(width, height);
        gl_viewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
        gl_scissor(m_scissor[0], m_scissor[1], m_scissor[2], m_scissor[3]);
    }
#endif
    publish_content_rect();
}

void RenderBridge::set_video_frame(uint32_t width, uint32_t height, const void* rgba_pixels) {
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::set_video_frame(width, height, rgba_pixels);
    }
#else
    (void)width; (void)height; (void)rgba_pixels;
#endif
}

void RenderBridge::clear_video_frame() {
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::clear_video_frame();
    }
#endif
}

uint64_t RenderBridge::egl_get_display(uint64_t native_display) {
    (void)native_display;
    constexpr uint64_t EGL_DUMMY_DISPLAY = 0x7f60400000ULL;
    std::cout << "[EGL] eglGetDisplay(native=" << native_display << ") -> 0x"
              << std::hex << EGL_DUMMY_DISPLAY << std::dec << "\n";
    return EGL_DUMMY_DISPLAY;
}

uint32_t RenderBridge::egl_initialize(uint64_t dpy, int32_t* major, int32_t* minor) {
    (void)dpy;
    if (major) *major = 1;
    if (minor) *minor = 5;
    std::cout << "[EGL] eglInitialize(major=1, minor=5) -> EGL_TRUE\n";
    return 1;
}

uint32_t RenderBridge::egl_terminate(uint64_t dpy) {
    (void)dpy;
    std::cout << "[EGL] eglTerminate() -> EGL_TRUE\n";
    return 1;
}

uint32_t RenderBridge::egl_choose_config(uint64_t dpy, const int32_t* attrib_list,
                                         uint64_t* configs, int32_t config_size,
                                         int32_t* num_config) {
    (void)dpy;
    (void)attrib_list;
    constexpr uint64_t EGL_DUMMY_CONFIG = 0x7f60403000ULL;
    if (configs && config_size > 0) {
        configs[0] = EGL_DUMMY_CONFIG;
    }
    if (num_config) {
        *num_config = 1;
    }
    return 1;
}

uint32_t RenderBridge::egl_get_config_attrib(uint64_t dpy, uint64_t config,
                                             int32_t attribute, int32_t* value) {
    (void)dpy;
    (void)config;
    if (!value) return 0;

    switch (attribute) {
        case 0x3024: *value = 8; break;      // EGL_RED_SIZE
        case 0x3023: *value = 8; break;      // EGL_GREEN_SIZE
        case 0x3022: *value = 8; break;      // EGL_BLUE_SIZE
        case 0x3021: *value = 8; break;      // EGL_ALPHA_SIZE
        case 0x3025: *value = 24; break;     // EGL_DEPTH_SIZE
        case 0x3026: *value = 8; break;      // EGL_STENCIL_SIZE
        case 0x3020: *value = 32; break;     // EGL_BUFFER_SIZE
        case 0x3028: *value = 1; break;      // EGL_CONFIG_ID
        case 0x3033: *value = 0x0004; break; // EGL_SURFACE_TYPE (EGL_WINDOW_BIT)
        case 0x3040: *value = 0x0044; break; // EGL_RENDERABLE_TYPE (ES2 | ES3)
        case 0x3031: *value = 0; break;      // EGL_SAMPLES
        case 0x3032: *value = 0; break;      // EGL_SAMPLE_BUFFERS
        default:     *value = 0; break;
    }
    return 1;
}

uint64_t RenderBridge::egl_create_window_surface(uint64_t dpy, uint64_t config,
                                                 uint64_t native_window,
                                                 const int32_t* attrib_list) {
    (void)dpy;
    (void)config;
    (void)native_window;
    (void)attrib_list;
    constexpr uint64_t EGL_DUMMY_SURFACE = 0x7f60402000ULL;
    std::cout << "[EGL] eglCreateWindowSurface -> 0x" << std::hex
              << EGL_DUMMY_SURFACE << std::dec << "\n";
    return EGL_DUMMY_SURFACE;
}

uint64_t RenderBridge::egl_create_context(uint64_t dpy, uint64_t config,
                                          uint64_t share_context,
                                          const int32_t* attrib_list) {
    (void)dpy;
    (void)config;
    (void)share_context;
    (void)attrib_list;
    constexpr uint64_t EGL_DUMMY_CONTEXT = 0x7f60401000ULL;
    std::cout << "[EGL] eglCreateContext -> 0x" << std::hex
              << EGL_DUMMY_CONTEXT << std::dec << "\n";
    return EGL_DUMMY_CONTEXT;
}

uint32_t RenderBridge::egl_make_current(uint64_t dpy, uint64_t draw,
                                        uint64_t read, uint64_t ctx) {
    (void)dpy;
    const bool changed = (m_current_draw_surface != draw ||
                          m_current_read_surface != read ||
                          m_current_context != ctx);
    m_current_draw_surface = draw;
    m_current_read_surface = read;
    m_current_context = ctx;
    if (changed) {
        std::cout << "[EGL] eglMakeCurrent(draw=0x" << std::hex << draw
                  << ", read=0x" << read << ", ctx=0x" << ctx << std::dec << ") -> EGL_TRUE\n";
    }
    return 1;
}

uint32_t RenderBridge::egl_swap_buffers(uint64_t dpy, uint64_t surface) {
    (void)dpy;
    (void)surface;
    end_frame_and_present();
    return 1;
}

void RenderBridge::set_vsync_enabled(bool enabled) {
    m_vsync_enabled = enabled;
}

void RenderBridge::set_exposure(float light) {
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend()) {
        gfx::set_exposure(light);
    }
#else
    (void)light;
#endif
}

void RenderBridge::set_color_grading(float brightness_mul, float contrast_mul, float saturation_mul) {
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend()) {
        gfx::set_color_grading(brightness_mul, contrast_mul, saturation_mul);
    }
#else
    (void)brightness_mul; (void)contrast_mul; (void)saturation_mul;
#endif
}

void RenderBridge::set_upload_filter(UploadFilter filter) {
    t_upload_filter = filter;
}

void RenderBridge::set_texture_clamped(uint32_t tex_id, uint8_t axes) {
    if (tex_id == 0) return;
    const auto found = m_clamped_textures.find(tex_id);
    if (axes == (found != m_clamped_textures.end() ? found->second : 0)) return;
    if (axes) m_clamped_textures[tex_id] = axes;
    else m_clamped_textures.erase(found);
#if defined(LCS_HAS_GPU_BACKEND)
    uint32_t wrap_s = 0x2901, wrap_t = 0x2901;  // an axis left alone keeps the wrap mode the game asked for
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (auto it = m_textures.find(tex_id); it != m_textures.end()) {
            wrap_s = it->second.wrap_s;
            wrap_t = it->second.wrap_t;
        }
    }
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::set_texture_param(tex_id, 0x2802, static_cast<int32_t>(axes & kClampS ? 0x812F : wrap_s));
        gfx::set_texture_param(tex_id, 0x2803, static_cast<int32_t>(axes & kClampT ? 0x812F : wrap_t));
    }
#endif
}

void RenderBridge::set_texture_is_tyre(uint32_t tex_id, uint8_t kind) {
    if (tex_id == 0 || tex_id > (1u << 22)) return;
    if (kind != 2) m_hubcap_src.erase(tex_id);  // the GL name now holds another texture
    if (tex_id >= m_tyre_textures.size()) {
        if (!kind) return;
        m_tyre_textures.resize(static_cast<size_t>(tex_id) + 256u, 0);
    }
    m_tyre_textures[tex_id] = kind;
}

// The wheel models are 16-sided: tyre and hub show straight edges all around. Every edge that runs
// around the wheel's axis (x) is split at its middle and the new vertex is put on the circle (mid
// angle, mean radius; normal and texcoord interpolated), twice by default: 64 sides
// (LCS_WHEEL_ROUND=1: 32, =0: off). Done once per mesh on the CPU copy of the game's buffers, the
// rounded vertices and indices appended to them and drawn instead of the original range; the
// original files are untouched and the copy is rebuilt whenever the game rewrites the buffers.
bool RenderBridge::round_wheel_mesh(int32_t& count, uint32_t index_type, const void*& indices) {
    static const int s_passes = [] {
        const char* e = std::getenv("LCS_WHEEL_ROUND");
        return e ? std::clamp(std::atoi(e), 0, 2) : 2;
    }();
    if (s_passes == 0 || index_type != 0x1403 || count < 3) return false;
    auto& attribs = get_program_attribs(m_bound_program);
    int32_t pos_loc = -1, uv_loc = -1, nrm_loc = -1;
    if (auto it = m_programs.find(m_bound_program); it != m_programs.end()) {
        const auto& al = it->second.attrib_locations;
        if (auto f = al.find("in_position"); f != al.end()) pos_loc = f->second;
        if (auto f = al.find("in_texcoord"); f != al.end()) uv_loc = f->second;
        if (auto f = al.find("in_normal"); f != al.end()) nrm_loc = f->second;
    }
    if (pos_loc < 0 || pos_loc >= 16 || uv_loc < 0 || uv_loc >= 16 || nrm_loc < 0 || nrm_loc >= 16) return false;
    const auto& pa = attribs[pos_loc];
    const auto& ta = attribs[uv_loc];
    const auto& na = attribs[nrm_loc];
    if (!pa.enabled || !ta.enabled || !na.enabled || pa.vbo_id == 0 || ta.vbo_id != pa.vbo_id || na.vbo_id != pa.vbo_id) return false;
    if (pa.type != 0x1402 || ta.type != 0x1401 || na.type != 0x1402 || pa.stride <= 0 ||
        ta.stride != pa.stride || na.stride != pa.stride) {
        return false;
    }
    GLBufferObject* vbo = lookup_buffer_fast(pa.vbo_id);
    GLBufferObject* ebo = lookup_buffer_fast(m_bound_element_buffer);
    if (!vbo || !ebo) return false;
    const uint64_t first = reinterpret_cast<uint64_t>(indices);
    const uint64_t key = (static_cast<uint64_t>(pa.vbo_id) * 0x9E3779B1ull) ^ (static_cast<uint64_t>(m_bound_element_buffer) << 21) ^
                         first ^ (static_cast<uint64_t>(count) << 44);
    auto& entry = m_wheel_rounded[key];
    if (entry.vbo_version == vbo->version && entry.ebo_version == ebo->version && entry.vbo_version != 0) {
        if (!entry.ok) return false;
        count = entry.count;
        indices = reinterpret_cast<const void*>(entry.first);
        return true;
    }
    entry = WheelRoundEntry{vbo->version, ebo->version, 0, 0, false};

    const size_t stride = static_cast<size_t>(pa.stride);
    const size_t base_verts = vbo->data.size() / stride;
    if (first + static_cast<size_t>(count) * 2u > ebo->data.size() || base_verts == 0) return false;
    std::vector<uint32_t> tri(static_cast<size_t>(count));
    for (int32_t k = 0; k < count; ++k) {
        uint16_t v = 0;
        std::memcpy(&v, ebo->data.data() + first + static_cast<size_t>(k) * 2u, 2);
        if (v >= base_verts) return false;
        tri[static_cast<size_t>(k)] = v;
    }

    std::vector<uint8_t> added;  // vertices appended after the buffer's own
    auto vtx = [&](uint32_t v) -> const uint8_t* {
        return v < base_verts ? vbo->data.data() + v * stride : added.data() + (v - base_verts) * stride;
    };
    auto pos = [&](uint32_t v, int16_t out[3]) { std::memcpy(out, vtx(v) + pa.pointer, 6); };
    float cy = 0.0f, cz = 0.0f;  // the wheel's axis in y/z (car wheels: the origin)
    float kz = 1.0f;             // z scaled to y's units (bike positions may be quantised per axis)
    auto radius_angle = [&](uint32_t v, float& r, float& a) {
        int16_t p[3];
        pos(v, p);
        const float y = static_cast<float>(p[1]) - cy, z = (static_cast<float>(p[2]) - cz) * kz;
        r = std::sqrt(y * y + z * z);
        a = std::atan2(z, y);
    };
    constexpr float kPi = 3.14159265358979f;
    // Bikes have no wheel texture of their own: their wheels use the bike's texture, like the rest of
    // the bike (kind 3), and their positions are quantised around an offset, sometimes with another
    // scale in z than in y (the Sanchez: z twice y). Only meshes shaped like a wheel are rounded,
    // about the centre of their y/z bounds with z scaled to y's span: narrower in x than the radius
    // (in the larger of the two scales: the noodle scooter's rear tyre is stored with x and z twice y),
    // nearly nothing outside the circle (corners of a square part reach 1.41), an eighth of the
    // vertices on the rim (the Angel's spoked wheels: a seventh) and the rim covering every octant.
    // The verdict is cached with the mesh like the rounded copy.
    if (m_tyre_textures[m_bound_textures[0]] == 3) {
        std::vector<uint32_t> uniq(tri);
        std::sort(uniq.begin(), uniq.end());
        uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (uint32_t v : uniq) {
            int16_t p[3];
            pos(v, p);
            for (int k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], static_cast<float>(p[k]));
                hi[k] = std::max(hi[k], static_cast<float>(p[k]));
            }
        }
        cy = 0.5f * (lo[1] + hi[1]);
        cz = 0.5f * (lo[2] + hi[2]);
        const float span_y = hi[1] - lo[1], span_z = hi[2] - lo[2];
        const float aspect = span_z > 0.0f ? span_y / span_z : 0.0f;
        kz = aspect;
        const float radius = 0.5f * span_y;
        size_t rim = 0, outside = 0;
        uint32_t octants = 0;
        for (uint32_t v : uniq) {
            float r = 0.0f, a = 0.0f;
            radius_angle(v, r, a);
            if (r > 1.1f * radius) ++outside;
            if (r >= 0.8f * radius) {
                ++rim;
                octants |= 1u << (static_cast<int>((a + kPi) / (2.0f * kPi) * 8.0f) & 7);
            }
        }
        const bool wheel = uniq.size() >= 16 && radius >= 64.0f && aspect >= 0.4f && aspect <= 2.5f &&
                           hi[0] - lo[0] <= 0.45f * std::max(span_y, span_z) && outside * 50 <= uniq.size() && octants == 0xffu &&
                           rim * 8 >= uniq.size();
        if (!wheel) kz = 1.0f;
        static const bool s_diag = std::getenv("LCS_DIAG_BIKE_WHEEL") != nullptr;
        static int s_diag_n = 0;
        if (s_diag && wheel && uniq.size() >= 100) {
            const std::string path = "scratch/bike_mesh_" + std::to_string(pa.vbo_id) + ".txt";
            if (FILE* f = std::fopen(path.c_str(), "w")) {
                std::fprintf(f, "# x y z r/radius angle_deg u v (centre %g %g, radius %g)\n", cy, cz, radius);
                for (uint32_t v : uniq) {
                    int16_t p[3];
                    pos(v, p);
                    float r = 0.0f, a = 0.0f;
                    radius_angle(v, r, a);
                    std::fprintf(f, "%d %d %d %.3f %.1f %u %u\n", p[0], p[1], p[2], r / radius, a * 57.29578f, vtx(v)[ta.pointer], vtx(v)[ta.pointer + 1]);
                }
                std::fclose(f);
            }
            // and its triangles: vertex ids, then position and texcoord per corner
            const std::string tpath = "scratch/bike_tris_" + std::to_string(pa.vbo_id) + ".txt";
            if (FILE* f = std::fopen(tpath.c_str(), "w")) {
                for (size_t t = 0; t + 2 < tri.size(); t += 3) {
                    for (int k = 0; k < 3; ++k) {
                        int16_t p[3];
                        pos(tri[t + k], p);
                        std::fprintf(f, "%u %d %d %d %u %u%s", tri[t + k], p[0], p[1], p[2], vtx(tri[t + k])[ta.pointer],
                                     vtx(tri[t + k])[ta.pointer + 1], k < 2 ? " | " : "\n");
                    }
                }
                std::fclose(f);
            }
        }
        if (s_diag && s_diag_n++ < 80) {
            std::cout << "[BikeWheel] tex " << m_bound_textures[0] << " vbo " << pa.vbo_id << " tris " << count / 3
                      << " verts " << uniq.size() << " radius " << radius << " width " << hi[0] - lo[0] << " span " << span_y << "/"
                      << span_z << " rim " << rim << " outside " << outside << " oct " << std::hex << octants << std::dec << (wheel ? " WHEEL" : "") << "\n";
        }
        if (!wheel) return false;
    }
    float rmax = 0.0f;
    for (uint32_t v : tri) {
        float r = 0.0f, a = 0.0f;
        radius_angle(v, r, a);
        rmax = std::max(rmax, r);
    }
    if (rmax < 1.0f) return false;
    const float rmin_split = 0.3f * rmax;  // hub centres and spokes are not split

    auto angle_delta = [&](float a0, float a1) {
        float d = a1 - a0;
        while (d > kPi) d -= 2.0f * kPi;
        while (d < -kPi) d += 2.0f * kPi;
        return d;
    };
    // Bike wheels only split edges between vertices on the wheel's angular grid: the corners of its
    // polygon (the outermost vertices, evenly spaced) and, in later passes, the midpoints between
    // them; the diagonals across the rim rings must be split too, or the rim texture waves. Without
    // an even grid, only edges along one circle (both ends within 3% of the same radius) are split.
    // LCS_WHEEL_ROUND_BIKE_GRID=0 splits every edge.
    static const bool s_bike_grid = [] {
        const char* e = std::getenv("LCS_WHEEL_ROUND_BIKE_GRID");
        return !(e && e[0] == '0');
    }();
    const bool bike = s_bike_grid && m_tyre_textures[m_bound_textures[0]] == 3;
    float grid0 = 0.0f, grid_step = 0.0f;  // radians; 0: no even grid
    int cur_pass = 0;
    if (bike) {
        std::vector<float> corners;
        for (uint32_t v : tri) {
            float r = 0.0f, a = 0.0f;
            radius_angle(v, r, a);
            if (r >= 0.9f * rmax) corners.push_back(a);
        }
        std::sort(corners.begin(), corners.end());
        std::vector<float> distinct;
        for (float a : corners) {
            if (distinct.empty() || a - distinct.back() > 0.01f) distinct.push_back(a);
        }
        if (distinct.size() >= 2 && distinct.front() + 2.0f * kPi - distinct.back() <= 0.01f) distinct.pop_back();
        if (distinct.size() >= 6 && distinct.size() <= 64) {
            const float step = 2.0f * kPi / static_cast<float>(distinct.size());
            bool even = true;
            for (float a : distinct) {
                const float t = angle_delta(distinct.front(), a) / step;
                if (std::fabs(t - std::round(t)) * step > 0.01f) even = false;
            }
            if (even) {
                grid0 = distinct.front();
                grid_step = step;
            }
        }
        if (std::getenv("LCS_DIAG_BIKE_WHEEL")) {
            std::cout << "[BikeWheel] vbo " << pa.vbo_id << ": " << distinct.size() << " corner angles, grid "
                      << (grid_step > 0.0f ? "even" : "uneven (rings only)") << "\n";
        }
    }
    auto on_grid = [&](float a) {
        const float s = grid_step / static_cast<float>(1 << cur_pass);
        const float t = angle_delta(grid0, a) / s;
        return std::fabs(t - std::round(t)) * s <= 0.01f;
    };
    auto splits = [&](uint32_t p, uint32_t q) -> bool {
        float rp = 0, ap = 0, rq = 0, aq = 0;
        radius_angle(p, rp, ap);
        radius_angle(q, rq, aq);
        if (bike) {
            if (grid_step > 0.0f ? !(on_grid(ap) && on_grid(aq)) : std::fabs(rp - rq) > 0.03f * std::max(rp, rq)) return false;
        }
        return rp > rmin_split && rq > rmin_split && std::fabs(angle_delta(ap, aq)) > 0.02f;
    };
    auto degenerate = [&](uint32_t a, uint32_t b, uint32_t c) {
        int16_t pa3[3], pb3[3], pc3[3];
        pos(a, pa3); pos(b, pb3); pos(c, pc3);
        return std::memcmp(pa3, pb3, 6) == 0 || std::memcmp(pb3, pc3, 6) == 0 || std::memcmp(pa3, pc3, 6) == 0;
    };

    for (int pass = 0; pass < s_passes; ++pass) {
        cur_pass = pass;
        std::unordered_map<uint64_t, uint32_t> mids;
        auto mid = [&](uint32_t p, uint32_t q) -> uint32_t {
            const uint64_t k = (static_cast<uint64_t>(std::min(p, q)) << 32) | std::max(p, q);
            if (auto f = mids.find(k); f != mids.end()) return f->second;
            std::vector<uint8_t> v(vtx(p), vtx(p) + stride);
            const uint8_t* vq = vtx(q);
            float rp = 0, ap = 0, rq = 0, aq = 0;
            radius_angle(p, rp, ap);
            radius_angle(q, rq, aq);
            const float r = 0.5f * (rp + rq);
            const float a = ap + 0.5f * angle_delta(ap, aq);
            int16_t pp[3], pq[3];
            std::memcpy(pp, v.data() + pa.pointer, 6);
            std::memcpy(pq, vq + pa.pointer, 6);
            const int16_t np3[3] = {static_cast<int16_t>((pp[0] + pq[0]) / 2),
                                    static_cast<int16_t>(std::clamp(std::lround(cy + r * std::cos(a)), -32767L, 32767L)),
                                    static_cast<int16_t>(std::clamp(std::lround(cz + r * std::sin(a) / kz), -32767L, 32767L))};
            std::memcpy(v.data() + pa.pointer, np3, 6);
            int16_t na3[3], nb3[3];
            std::memcpy(na3, v.data() + na.pointer, 6);
            std::memcpy(nb3, vq + na.pointer, 6);
            float n[3] = {0.5f * (na3[0] + nb3[0]), 0.5f * (na3[1] + nb3[1]), 0.5f * (na3[2] + nb3[2])};
            const float la = std::sqrt(static_cast<float>(na3[0]) * na3[0] + static_cast<float>(na3[1]) * na3[1] + static_cast<float>(na3[2]) * na3[2]);
            const float lb = std::sqrt(static_cast<float>(nb3[0]) * nb3[0] + static_cast<float>(nb3[1]) * nb3[1] + static_cast<float>(nb3[2]) * nb3[2]);
            const float ln = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            const float scale = ln > 1e-3f ? 0.5f * (la + lb) / ln : 1.0f;
            const int16_t nn[3] = {static_cast<int16_t>(std::lround(n[0] * scale)), static_cast<int16_t>(std::lround(n[1] * scale)),
                                   static_cast<int16_t>(std::lround(n[2] * scale))};
            std::memcpy(v.data() + na.pointer, nn, 6);
            uint8_t* uv = v.data() + ta.pointer;
            uv[0] = static_cast<uint8_t>((uv[0] + vq[ta.pointer] + 1) / 2);
            uv[1] = static_cast<uint8_t>((uv[1] + vq[ta.pointer + 1] + 1) / 2);
            const uint32_t id = static_cast<uint32_t>(base_verts + added.size() / stride);
            added.insert(added.end(), v.begin(), v.end());
            mids.emplace(k, id);
            return id;
        };
        std::vector<uint32_t> out;
        out.reserve(tri.size() * 3);
        for (size_t t = 0; t + 2 < tri.size(); t += 3) {
            uint32_t a = tri[t], b = tri[t + 1], c = tri[t + 2];
            if (degenerate(a, b, c)) { out.insert(out.end(), {a, b, c}); continue; }
            bool sab = splits(a, b), sbc = splits(b, c), sca = splits(c, a);
            const int n = sab + sbc + sca;
            if (n == 0) { out.insert(out.end(), {a, b, c}); continue; }
            // rotate (keeping the winding) so the split edges come first: ab, then bc
            for (int r = 0; r < 3; ++r) {
                const bool ok = (n == 1 && sab) || (n == 2 && sab && sbc) || n == 3;
                if (ok) break;
                std::tie(a, b, c) = std::make_tuple(b, c, a);
                std::tie(sab, sbc, sca) = std::make_tuple(sbc, sca, sab);
            }
            const uint32_t mab = mid(a, b);
            if (n == 1) {
                out.insert(out.end(), {a, mab, c, mab, b, c});
            } else if (n == 2) {
                const uint32_t mbc = mid(b, c);
                // The quad a, mab, mbc, c is cut along its shorter diagonal (ties by position), never
                // by the corner order: double-sided meshes (the Sanchez's wheels) hold every face twice
                // with opposite windings, and the copies fought through each other once curved if
                // they were cut differently.
                auto key = [&](uint32_t v) {
                    int16_t p[3];
                    pos(v, p);
                    return std::array<int16_t, 3>{p[0], p[1], p[2]};
                };
                auto len2 = [&](uint32_t p, uint32_t q) {
                    const auto kp = key(p), kq = key(q);
                    const double dx = kp[0] - kq[0], dy = kp[1] - kq[1], dz = (kp[2] - kq[2]) * static_cast<double>(kz);
                    return dx * dx + dy * dy + dz * dz;
                };
                const double d_a = len2(a, mbc), d_c = len2(mab, c);
                const bool via_a = d_a != d_c ? d_a < d_c
                                              : std::min(key(a), key(mbc)) < std::min(key(mab), key(c));
                if (via_a) {
                    out.insert(out.end(), {mab, b, mbc, a, mab, mbc, a, mbc, c});
                } else {
                    out.insert(out.end(), {mab, b, mbc, a, mab, c, mab, mbc, c});
                }
            } else {
                const uint32_t mbc = mid(b, c), mca = mid(c, a);
                out.insert(out.end(), {a, mab, mca, mab, b, mbc, mca, mbc, c, mab, mbc, mca});
            }
        }
        tri.swap(out);
        if (base_verts + added.size() / stride >= 65535u) return false;
    }
    if (added.empty()) return false;

    // Append the new vertices and the rounded index list (2-byte aligned) to the game's buffers.
    vbo->data.insert(vbo->data.end(), added.begin(), added.end());
    if (ebo->data.size() & 1u) ebo->data.push_back(0);
    const uint64_t new_first = ebo->data.size();
    for (uint32_t v : tri) {
        const uint16_t s16 = static_cast<uint16_t>(v);
        ebo->data.push_back(static_cast<uint8_t>(s16 & 0xffu));
        ebo->data.push_back(static_cast<uint8_t>(s16 >> 8));
    }
    vbo->version++;
    ebo->version++;
    entry = WheelRoundEntry{vbo->version, ebo->version, new_first, static_cast<int32_t>(tri.size()), true};
    static int s_logged = 0;
    if (s_logged++ < 6 || (std::getenv("LCS_DIAG_BIKE_WHEEL") && s_logged % 50 == 0)) {
        std::cout << "[RenderBridge] Wheel mesh rounded (#" << s_logged << ", vbo bytes " << vbo->data.size() << "): vbo " << pa.vbo_id << ", " << count / 3 << " -> " << tri.size() / 3
                  << " triangles, +" << added.size() / stride << " vertices.\n";
    }
    count = entry.count;
    indices = reinterpret_cast<const void*>(new_first);
    return true;
}

// A dented car's part: the triangles of this draw, cut finer within the dents' reach, moved, in buffers of our own.
// Edges are cut by their ends' positions alone, so that neighbours that share an edge cut it alike. Null: draw it as it is.
const RenderBridge::DentedMesh* RenderBridge::dent_car_mesh(int32_t count, uint32_t index_type, const void* indices) {
    using lcs::game::gore::Vec;
    if (!lcs::game::dents::any.load(std::memory_order_relaxed) || index_type != 0x1403 || count < 3) return nullptr;
    const auto it = m_programs.find(m_bound_program);
    if (it == m_programs.end()) return nullptr;
    const auto& prog = it->second;
    if (prog.texture_params_off < 0 || prog.world_off < 0 || prog.skin_bones_off >= 0 ||
        static_cast<size_t>(prog.texture_params_off) + 16 > prog.uniform_staging.size() ||
        static_cast<size_t>(prog.world_off) + 64 > prog.uniform_staging.size()) return nullptr;
    float number = 0;
    std::memcpy(&number, prog.uniform_staging.data() + prog.texture_params_off + 8, 4);
    if (number < 2) return nullptr;  // most draws
    if (m_bound_textures[0] >= 0x3f000000u ||  // a wheel: our own hubcap texture (m_next_derived_texture), or the tread
        (m_bound_textures[0] < m_tyre_textures.size() && m_tyre_textures[m_bound_textures[0]])) return nullptr;
    const lcs::game::dents::Drawn car = lcs::game::dents::drawn(number);
    if (!car.body) return nullptr;

    const auto& attribs = get_program_attribs(m_bound_program);
    const auto place = [&](const char* name) {
        const auto f = prog.attrib_locations.find(name);
        return f != prog.attrib_locations.end() && f->second >= 0 && f->second < 16 ? f->second : -1;
    };
    const int32_t pos_at = place("in_position"), nrm_at = place("in_normal");
    if (pos_at < 0 || nrm_at < 0) return nullptr;
    const auto& pa = attribs[pos_at];
    const auto& na = attribs[nrm_at];
    const GLBufferObject* vbo = lookup_buffer_fast(pa.vbo_id);
    const GLBufferObject* ebo = lookup_buffer_fast(m_bound_element_buffer);
    if (!vbo || !ebo || pa.type != 0x1402 || na.type != 0x1402 || pa.stride <= 0) return nullptr;
    const size_t stride = static_cast<size_t>(pa.stride), first = reinterpret_cast<uint64_t>(indices);
    for (const auto& a : attribs)
        if (a.enabled && (a.vbo_id != pa.vbo_id || a.stride != pa.stride || a.pointer >= stride)) return nullptr;
    if (first + static_cast<size_t>(count) * 2 > ebo->data.size()) return nullptr;

    const uint64_t key = (car.body->car * 0x9E3779B97F4A7C15ull) ^ (static_cast<uint64_t>(pa.vbo_id) << 40) ^
                         (static_cast<uint64_t>(m_bound_element_buffer) << 20) ^ (first * 0x9E3779B1ull) ^ (static_cast<uint64_t>(count) << 48);
    ++m_dented_draws;
    if (m_dented.size() > 768 && !m_dented.count(key)) {  // the cars that are gone
        for (auto d = m_dented.begin(); d != m_dented.end();) {
            if (m_dented_draws - d->second.used < 4096) { ++d; continue; }
            if (d->second.vbo) m_dented_free.emplace_back(d->second.vbo, d->second.ebo);
            d = m_dented.erase(d);
        }
    }
    DentedMesh& mesh = m_dented[key];
    const bool fresh = mesh.body_version == 0;
    mesh.used = m_dented_draws;
    if (mesh.body_version == car.body->version && mesh.vbo_version == vbo->version && mesh.ebo_version == ebo->version)
        return mesh.count ? &mesh : nullptr;
    // A blast dents every car around at once: what does not fit in this frame keeps its shape for another one.
    if (std::exchange(m_dented_frame, m_frame_count) != m_frame_count) m_dented_ms = 0;
    if (m_dented_ms > 2.0) return mesh.count ? &mesh : nullptr;
    struct Clock {
        double& ms;
        const size_t& made;
        std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
        ~Clock() {
            const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
            ms += took;
            if (static const bool s_diag = std::getenv("LCS_DIAG_DENT") != nullptr; s_diag) std::printf("[Dents] made in %.2f ms, %zu triangles\n", took, made);
        }
    };
    size_t made = 0;
    const Clock clock{m_dented_ms, made};
    mesh.body_version = car.body->version, mesh.vbo_version = vbo->version, mesh.ebo_version = ebo->version, mesh.count = 0;

    if (fresh) {  // stored position -> world -> car
        float world[16];
        std::memcpy(world, prog.uniform_staging.data() + prog.world_off, sizeof(world));
        const auto& m = car.matrix;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 3; ++r) {
                double sum = 0;
                for (int k = 0; k < 3; ++k) sum += (static_cast<double>(world[c * 4 + k]) - (c == 3 ? m[12 + k] : 0.0)) * m[r * 4 + k];
                mesh.to_car[c * 4 + r] = c == 3 ? sum : sum / 32767.0;
            }
        static const bool s_diag = std::getenv("LCS_DIAG_DENT") != nullptr;
        if (s_diag) std::printf("[Dents] car %llu, mesh %u: %d triangles, at %.2f %.2f %.2f in the car, %.2f m a unit\n",
                                static_cast<unsigned long long>(car.body->car), pa.vbo_id, count / 3, mesh.to_car[12], mesh.to_car[13], mesh.to_car[14], mesh.to_car[0] * 32767.0);
    }
    const auto& t = mesh.to_car;
    if (std::fabs(t[12]) + std::fabs(t[13]) + std::fabs(t[14]) > 30.0) return nullptr;
    const double c0 = t[5] * t[10] - t[6] * t[9], c1 = t[6] * t[8] - t[4] * t[10], c2 = t[4] * t[9] - t[5] * t[8];
    const double det = t[0] * c0 + t[1] * c1 + t[2] * c2;
    if (std::fabs(det) < 1e-24) return nullptr;
    const double back[9] = {c0 / det, (t[9] * t[2] - t[10] * t[1]) / det, (t[1] * t[6] - t[2] * t[5]) / det,  // its inverse, by columns
                            c1 / det, (t[10] * t[0] - t[8] * t[2]) / det, (t[2] * t[4] - t[0] * t[6]) / det,
                            c2 / det, (t[8] * t[1] - t[9] * t[0]) / det, (t[0] * t[5] - t[1] * t[4]) / det};
    const auto turn = [&](const double* m, int step, Vec v) {
        return Vec{static_cast<float>(m[0] * v.x + m[step] * v.y + m[step * 2] * v.z), static_cast<float>(m[1] * v.x + m[step + 1] * v.y + m[step * 2 + 1] * v.z),
                   static_cast<float>(m[2] * v.x + m[step + 2] * v.y + m[step * 2 + 2] * v.z)};
    };
    const Vec origin{static_cast<float>(t[12]), static_cast<float>(t[13]), static_cast<float>(t[14])};

    std::vector<uint8_t> verts;
    std::vector<Vec> pos;
    std::vector<uint32_t> tri;
    std::unordered_map<uint32_t, uint32_t> own;
    for (int32_t i = 0; i < count; ++i) {
        uint16_t v = 0;
        std::memcpy(&v, ebo->data.data() + first + static_cast<size_t>(i) * 2, 2);
        const auto [slot, added] = own.emplace(v, static_cast<uint32_t>(pos.size()));
        if (added) {
            const size_t from = v * stride;
            if (from + stride > vbo->data.size()) return nullptr;
            verts.insert(verts.end(), vbo->data.begin() + from, vbo->data.begin() + from + stride);
            int16_t p[3];
            std::memcpy(p, vbo->data.data() + from + pa.pointer, 6);
            pos.push_back(turn(t.data(), 4, {float(p[0]), float(p[1]), float(p[2])}) + origin);
        }
        tri.push_back(slot->second);
    }
    // The dents that reach this part. A mark is not for glass: its two sheets would cross.
    Vec low = pos[0], high = pos[0];
    for (const Vec p : pos) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
    std::vector<lcs::game::dents::Dent> dents;
    std::vector<std::pair<Vec, Vec>> boxes;  // round what each of them can move
    const auto apart = [](const std::pair<Vec, Vec>& box, Vec lo, Vec hi) {
        return box.second.x < lo.x || box.first.x > hi.x || box.second.y < lo.y || box.first.y > hi.y || box.second.z < lo.z || box.first.z > hi.z;
    };
    for (const auto& d : car.body->dents) {
        if (m_blend_enabled && lcs::game::dents::is_mark(d)) continue;
        const std::pair<Vec, Vec> box = lcs::game::dents::box_of(d);
        if (apart(box, low, high)) continue;
        dents.push_back(d), boxes.push_back(box);
    }
    if (dents.empty()) return nullptr;
    const auto cut = [&](Vec a, Vec b) {  // longer than 13 cm and near a dent, or 5 cm and near a mark; the same from either end
        if (std::tie(b.x, b.y, b.z) < std::tie(a.x, a.y, a.z)) std::swap(a, b);
        const Vec ab = b - a;
        const float len2 = dot(ab, ab);
        if (len2 < 0.05f * 0.05f) return false;
        const Vec lo{a.x, std::min(a.y, b.y), std::min(a.z, b.z)}, hi{b.x, std::max(a.y, b.y), std::max(a.z, b.z)};
        for (size_t i = 0; i < dents.size(); ++i)
            if (const auto& d = dents[i]; !apart(boxes[i], lo, hi) && (len2 >= 0.13f * 0.13f || lcs::game::dents::is_mark(d)) && lcs::game::dents::touches(d, a, b)) return true;
        return false;
    };
    for (int pass = 0; pass < 5; ++pass) {
        std::unordered_map<uint64_t, uint32_t> halves;
        const auto half = [&](uint32_t a, uint32_t b) {
            const auto [slot, added] = halves.emplace(static_cast<uint64_t>(std::min(a, b)) << 32 | std::max(a, b), static_cast<uint32_t>(pos.size()));
            if (added) {
                std::vector<uint8_t> v(verts.begin() + a * stride, verts.begin() + (a + 1) * stride);
                const uint8_t* other = verts.data() + b * stride;
                for (const auto& at : attribs) {
                    if (!at.enabled) continue;
                    for (int32_t k = 0; k < at.size; ++k) {
                        const auto mix = [&](auto one) {
                            auto two = one;
                            const size_t o = at.pointer + static_cast<size_t>(k) * sizeof(one);
                            if (o + sizeof(one) > stride) return;
                            std::memcpy(&one, v.data() + o, sizeof(one));
                            std::memcpy(&two, other + o, sizeof(two));
                            one = static_cast<decltype(one)>((one + two) / 2);
                            std::memcpy(v.data() + o, &one, sizeof(one));
                        };
                        if (at.type == 0x1401) mix(uint8_t{});
                        else if (at.type == 0x1400) mix(int8_t{});
                        else if (at.type == 0x1402) mix(int16_t{});
                        else if (at.type == 0x1403) mix(uint16_t{});
                        else if (at.type == 0x1406) mix(float{});
                    }
                }
                verts.insert(verts.end(), v.begin(), v.end());
                pos.push_back((pos[a] + pos[b]) * 0.5f);
            }
            return slot->second;
        };
        std::vector<uint32_t> out;
        bool any = false;
        for (size_t i = 0; i < tri.size(); i += 3) {
            uint32_t a = tri[i], b = tri[i + 1], c = tri[i + 2];
            bool ab = cut(pos[a], pos[b]), bc = cut(pos[b], pos[c]), ca = cut(pos[c], pos[a]);
            const int n = ab + bc + ca;
            if (n) any = true;
            // turned so that the one cut edge, or the first of two, is ab
            while (n == 1 ? !ab : n == 2 ? ca : false) {
                const uint32_t v = a;
                a = b, b = c, c = v;
                const bool e = ab;
                ab = bc, bc = ca, ca = e;
            }
            if (n == 0) out.insert(out.end(), {a, b, c});
            else if (n == 1) { const uint32_t m = half(a, b); out.insert(out.end(), {a, m, c, m, b, c}); }
            else if (n == 2) { const uint32_t m = half(a, b), o = half(b, c); out.insert(out.end(), {m, b, o, a, m, o, a, o, c}); }
            else { const uint32_t m = half(a, b), o = half(b, c), q = half(c, a); out.insert(out.end(), {a, m, q, m, b, o, q, o, c, m, o, q}); }
        }
        if (!any || pos.size() > 65000u) break;
        tri.swap(out);
    }
    if (pos.size() > 65535u) return nullptr;
    bool bent = false;
    std::vector<bool> touched(pos.size());
    for (size_t v = 0; v < pos.size(); ++v) {
        const Vec to = lcs::game::dents::moved(dents, pos[v]);
        if (dot(to - pos[v], to - pos[v]) < 1e-8f) continue;
        bent = touched[v] = true;
        const auto put = [&](size_t offset, Vec value) {
            const int16_t s[3] = {static_cast<int16_t>(std::clamp(value.x, -32767.0f, 32767.0f)), static_cast<int16_t>(std::clamp(value.y, -32767.0f, 32767.0f)),
                                  static_cast<int16_t>(std::clamp(value.z, -32767.0f, 32767.0f))};
            std::memcpy(verts.data() + v * stride + offset, s, 6);
        };
        put(pa.pointer, turn(back, 3, to - origin));
        int16_t n[3];
        std::memcpy(n, verts.data() + v * stride + na.pointer, 6);
        const Vec normal = lcs::game::gore::unit(turn(t.data(), 4, {float(n[0]), float(n[1]), float(n[2])}) * 32767.0f, {0, 0, 1});
        put(na.pointer, lcs::game::gore::unit(turn(back, 3, lcs::game::dents::bent_normal(dents, pos[v], normal)) * (1.0f / 32767.0f), {0, 0, 1}) * 127.0f);
    }
    if (!bent) return nullptr;

    // Parts meet along edges cut at different places, and bent they leave slits between them: every open edge that moved gets a
    // narrow strip behind it, along its normals. An edge is open when no other triangle has its two places, whatever the
    // vertices' texture. Not on glass, where one would see it.
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> open;
    std::map<std::tuple<int, int, int>, uint32_t> places;
    std::vector<uint32_t> spot(pos.size());
    for (size_t v = 0; v < pos.size(); ++v)
        spot[v] = places.emplace(std::tuple(static_cast<int>(std::lround(pos[v].x * 2000)), static_cast<int>(std::lround(pos[v].y * 2000)), static_cast<int>(std::lround(pos[v].z * 2000))), static_cast<uint32_t>(v)).first->second;
    if (!m_blend_enabled) for (size_t i = 0; i < tri.size(); ++i) {
        const uint32_t from = tri[i], to = tri[i % 3 == 2 ? i - 2 : i + 1], a = spot[from], b = spot[to];
        const uint64_t edge = static_cast<uint64_t>(std::min(a, b)) << 32 | std::max(a, b);
        if (!open.erase(edge)) open.emplace(edge, std::pair{from, to});
    }
    std::unordered_map<uint32_t, uint32_t> behind;
    const auto back_of = [&](uint32_t v) {
        const auto [slot, added] = behind.emplace(v, static_cast<uint32_t>(verts.size() / stride));
        if (added) {
            std::vector<uint8_t> copy(verts.begin() + v * stride, verts.begin() + (v + 1) * stride);
            int16_t p[3], n[3];
            std::memcpy(p, copy.data() + pa.pointer, 6);
            std::memcpy(n, copy.data() + na.pointer, 6);
            const Vec in = turn(back, 3, lcs::game::gore::unit(turn(t.data(), 4, {float(n[0]), float(n[1]), float(n[2])}) * 32767.0f, {0, 0, 1}) * -0.02f);
            const float to[3] = {in.x, in.y, in.z};
            for (int k = 0; k < 3; ++k) p[k] = static_cast<int16_t>(std::clamp(p[k] + to[k], -32767.0f, 32767.0f));
            std::memcpy(copy.data() + pa.pointer, p, 6);
            verts.insert(verts.end(), copy.begin(), copy.end());
        }
        return slot->second;
    };
    for (const auto& [edge, ends] : open) {
        const auto [a, b] = ends;
        if (!touched[a] && !touched[b]) continue;
        if (verts.size() / stride + 2 > 65535u) break;
        const uint32_t c = back_of(a), e = back_of(b);
        tri.insert(tri.end(), {a, c, b, b, c, e, a, b, c, b, e, c}); // both faces
    }

    if (!mesh.vbo) {
        if (!m_dented_free.empty()) {
            std::tie(mesh.vbo, mesh.ebo) = m_dented_free.back();
            m_dented_free.pop_back();
        } else {
            gl_gen_buffers(1, &mesh.vbo);
            gl_gen_buffers(1, &mesh.ebo);
        }
    }
    const auto fill = [&](uint32_t id, uint32_t target, const void* data, size_t size) {
        const std::lock_guard<std::mutex> lock(m_mutex);
        GLBufferObject& b = m_buffers[id];
        b.id = id, b.target = target, b.usage = 0x88E4;
        b.data.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
        ++b.version;
    };
    std::vector<uint16_t> list(tri.begin(), tri.end());
    made = tri.size() / 3;
    fill(mesh.vbo, 0x8892, verts.data(), verts.size());
    fill(mesh.ebo, kGLElementArrayBuffer, list.data(), list.size() * 2);
    ++m_buffer_table_epoch;
    mesh.count = static_cast<int32_t>(list.size());
    return &mesh;
}

template <class Draw> void RenderBridge::draw_dented(int32_t& count, uint32_t index_type, const void*& indices, Draw&& draw) {
    const DentedMesh* mesh = dent_car_mesh(count, index_type, indices);
    if (!mesh) return draw();
    GLVaoObject& vao = m_vaos[m_bound_vao];
    const GLVaoObject saved = vao;
    const uint32_t saved_ebo = m_bound_element_buffer;
    for (auto& a : vao.attribs)
        if (a.enabled) a.vbo_id = mesh->vbo;
    vao.element_buffer = m_bound_element_buffer = mesh->ebo;
    vao.cached_valid = false;
    count = mesh->count, indices = nullptr;
    draw();
    vao = saved;
    m_bound_element_buffer = saved_ebo;
}

// Hubcaps (wheel_*_q) hold a quarter of the wheel face with the hub in the texture's corner, and
// every wedge of the hub (one per bolt) maps the sector from -180 degrees to -180 + 360 / wedges
// around it. The texture does not match itself across that sector, so each wedge edge showed as a
// light radial line. The first draw of a hubcap mesh measures its wedges from the texcoords; a copy
// of the texture (kept at load, UploadFilter::KeepCopy) is faded towards the mean of both sector
// edges near each edge, uploaded as a texture of its own and bound for that mesh's draws.
// LCS_HUBCAP_SMOOTH=0 keeps the hubcaps as shipped.
uint32_t RenderBridge::hubcap_texture_for_draw(int32_t count, uint32_t index_type, const void* indices) {
#if defined(LCS_HAS_GPU_BACKEND)
    static const bool s_enabled = [] {
        const char* e = std::getenv("LCS_HUBCAP_SMOOTH");
        return !(e && e[0] == '0');
    }();
    if (!s_enabled || index_type != 0x1403 || count < 3) return 0;
    if (m_backend != gfx::active_backend() || !gfx::is_initialized()) return 0;
    const uint32_t tex = m_bound_textures[0];
    auto src_it = m_hubcap_src.find(tex);
    if (src_it == m_hubcap_src.end() || src_it->second.rgba.empty()) return 0;
    const HubcapSource& src = src_it->second;

    auto& attribs = get_program_attribs(m_bound_program);
    int32_t pos_loc = -1, uv_loc = -1;
    float tp[2] = {1.0f, 1.0f};
    if (auto it = m_programs.find(m_bound_program); it != m_programs.end()) {
        const auto& al = it->second.attrib_locations;
        if (auto f = al.find("in_position"); f != al.end()) pos_loc = f->second;
        if (auto f = al.find("in_texcoord"); f != al.end()) uv_loc = f->second;
        if (auto ul = it->second.uniform_locations.find("vc_ins_vec4_texture_params"); ul != it->second.uniform_locations.end()) {
            uint32_t off = 0, sz = 0;
            if (get_uniform_layout_offset(m_bound_program, ul->second, off, sz) && off + 8 <= it->second.uniform_staging.size())
                std::memcpy(tp, it->second.uniform_staging.data() + off, sizeof(tp));
        }
    }
    if (pos_loc < 0 || pos_loc >= 16 || uv_loc < 0 || uv_loc >= 16) return 0;
    const auto& pa = attribs[pos_loc];
    const auto& ta = attribs[uv_loc];
    if (!pa.enabled || !ta.enabled || pa.vbo_id == 0 || ta.vbo_id != pa.vbo_id || pa.type != 0x1402 || ta.type != 0x1401 ||
        pa.stride <= 0 || ta.stride != pa.stride) {
        return 0;
    }
    GLBufferObject* vbo = lookup_buffer_fast(pa.vbo_id);
    GLBufferObject* ebo = lookup_buffer_fast(m_bound_element_buffer);
    if (!vbo || !ebo) return 0;
    const uint64_t first = reinterpret_cast<uint64_t>(indices);
    const uint64_t key = (static_cast<uint64_t>(pa.vbo_id) * 0x9E3779B1ull) ^ (static_cast<uint64_t>(m_bound_element_buffer) << 21) ^
                         first ^ (static_cast<uint64_t>(count) << 44) ^ (static_cast<uint64_t>(tex) << 52);
    HubcapMesh& mesh = m_hubcap_mesh[key];
    if (mesh.vbo_version != vbo->version || mesh.ebo_version != ebo->version) {
        mesh = HubcapMesh{vbo->version, ebo->version, 0, {0.0f, 0.0f}};
        const size_t stride = static_cast<size_t>(pa.stride);
        const size_t verts = vbo->data.size() / stride;
        if (first + static_cast<size_t>(count) * 2u > ebo->data.size()) return 0;
        std::vector<uint16_t> ids(static_cast<size_t>(count));
        std::memcpy(ids.data(), ebo->data.data() + first, ids.size() * 2u);
        float rmax = 0.0f;
        for (uint16_t v : ids) {
            if (v >= verts) return 0;
            int16_t p[3];
            std::memcpy(p, vbo->data.data() + v * stride + pa.pointer, 6);
            rmax = std::max(rmax, std::sqrt(static_cast<float>(p[1]) * p[1] + static_cast<float>(p[2]) * p[2]));
        }
        if (rmax < 1.0f) return 0;
        // The hub: its texcoord is the sector's centre.
        double cu = 0.0, cv = 0.0;
        int hubs = 0;
        for (uint16_t v : ids) {
            int16_t p[3];
            std::memcpy(p, vbo->data.data() + v * stride + pa.pointer, 6);
            if (std::sqrt(static_cast<float>(p[1]) * p[1] + static_cast<float>(p[2]) * p[2]) < 0.05f * rmax) {
                const uint8_t* uv = vbo->data.data() + v * stride + ta.pointer;
                cu += uv[0];
                cv += uv[1];
                ++hubs;
            }
        }
        if (hubs == 0) return 0;
        cu /= hubs;
        cv /= hubs;
        // The angles the outer vertices map to around it: one sector from -180 degrees.
        float lo = 1e9f, hi = -1e9f;
        for (uint16_t v : ids) {
            int16_t p[3];
            std::memcpy(p, vbo->data.data() + v * stride + pa.pointer, 6);
            if (std::sqrt(static_cast<float>(p[1]) * p[1] + static_cast<float>(p[2]) * p[2]) < 0.5f * rmax) continue;
            const uint8_t* uv = vbo->data.data() + v * stride + ta.pointer;
            const double du = uv[0] - cu, dv = uv[1] - cv;
            if (du * du + dv * dv < 400.0) continue;
            float a = static_cast<float>(std::atan2(dv, du) * 57.29577951);
            if (a > 90.0f) a -= 360.0f;
            lo = std::min(lo, a);
            hi = std::max(hi, a);
        }
        const float span = hi - lo;
        const int n = span > 1.0f ? static_cast<int>(std::lround(360.0f / span)) : 0;
        if (n >= 3 && n <= 12 && std::fabs(360.0f / n - span) <= 4.0f && std::fabs(lo + 180.0f) <= 4.0f) {
            mesh.sectors = static_cast<uint8_t>(n);
            mesh.centre[0] = static_cast<float>(cu / 255.0 * tp[0] * src.width);
            mesh.centre[1] = static_cast<float>(cv / 255.0 * tp[1] * src.height);
        }
        static int s_logged = 0;
        if (s_logged++ < 8) {
            std::cout << "[RenderBridge] Hubcap mesh (texture " << tex << ", vbo " << pa.vbo_id << "): sector " << lo << ".." << hi
                      << " degrees -> " << static_cast<int>(mesh.sectors) << " wedges.\n";
        }
    }
    if (mesh.sectors == 0) return 0;

    HubcapDerived& derived = m_hubcap_derived[(static_cast<uint64_t>(tex) << 8) | mesh.sectors];
    if (derived.id != 0 && derived.generation == src.generation) return derived.id;

    // Fade towards the mean of both sector edges (sampled at the same radius) near each edge.
    const uint32_t w = src.width, h = src.height;
    const float cx = mesh.centre[0], cy = mesh.centre[1];
    const float sector = 360.0f / mesh.sectors, fade = sector / 8.0f;
    constexpr float kDeg = 3.14159265f / 180.0f;
    auto sample = [&](float x, float y, float out[4]) {
        x = std::clamp(x - 0.5f, 0.0f, static_cast<float>(w - 1));
        y = std::clamp(y - 0.5f, 0.0f, static_cast<float>(h - 1));
        const uint32_t x0 = static_cast<uint32_t>(x), y0 = static_cast<uint32_t>(y);
        const uint32_t x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        const float fx = x - x0, fy = y - y0;
        for (int c = 0; c < 4; ++c) {
            const float a = src.rgba[(y0 * w + x0) * 4 + c] * (1 - fx) + src.rgba[(y0 * w + x1) * 4 + c] * fx;
            const float b = src.rgba[(y1 * w + x0) * 4 + c] * (1 - fx) + src.rgba[(y1 * w + x1) * 4 + c] * fx;
            out[c] = a * (1 - fy) + b * fy;
        }
    };
    std::vector<uint8_t> rgba = src.rgba;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            const float r = std::sqrt(dx * dx + dy * dy);
            if (r < 0.5f) continue;
            float a = std::atan2(dy, dx) / kDeg;
            if (a > 90.0f) a -= 360.0f;
            const float t = a + 180.0f;
            if (t < -2.0f || t > sector + 2.0f) continue;
            const float tc = std::clamp(t, 0.0f, sector);
            float k = tc < fade ? tc / fade : (tc > sector - fade ? (sector - tc) / fade : 1.0f);
            if (k >= 1.0f) continue;
            k = k * k * (3.0f - 2.0f * k);
            float ea[4], eb[4];
            sample(cx - r, cy, ea);
            sample(cx + r * std::cos((sector - 180.0f) * kDeg), cy + r * std::sin((sector - 180.0f) * kDeg), eb);
            uint8_t* px = &rgba[(static_cast<size_t>(y) * w + x) * 4];
            for (int c = 0; c < 4; ++c) {
                const float mean = 0.5f * (ea[c] + eb[c]);
                px[c] = static_cast<uint8_t>(std::clamp(std::lround(mean + (px[c] - mean) * k), 0L, 255L));
            }
        }
    }
    // Clamped: the sector's edges run along the texture's last row and column, where repeat blended
    // in the first ones (the hubcap texcoords stay within 0..1.004).
    const uint32_t wrap_s = 0x812F, wrap_t = 0x812F;
    uint32_t mag = 0x2600, min = 0x2600;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (auto it = m_textures.find(tex); it != m_textures.end()) {
            mag = it->second.mag_filter; min = it->second.min_filter;
        }
    }
    uint32_t mips = 1;
    if (wants_mip_chain(min)) mips = build_mip_chain(rgba, w, h);
    if (derived.id == 0) derived.id = m_next_derived_texture++;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto& t = m_textures[derived.id];
        t.id = derived.id; t.target = 0x0DE1; t.width = w; t.height = h;
        t.internal_format = kGLRGBA; t.format = kGLRGBA; t.type = 0x1401u;
        t.wrap_s = wrap_s; t.wrap_t = wrap_t; t.mag_filter = mag; t.min_filter = min;
    }
    gfx::upload_texture_rgba8(derived.id, w, h, std::move(rgba), mips);
    gfx::set_texture_param(derived.id, 0x2802, static_cast<int32_t>(wrap_s));
    gfx::set_texture_param(derived.id, 0x2803, static_cast<int32_t>(wrap_t));
    gfx::set_texture_param(derived.id, 0x2800, static_cast<int32_t>(mag));
    gfx::set_texture_param(derived.id, 0x2801, static_cast<int32_t>(min));
    derived.generation = src.generation;
    std::cout << "[RenderBridge] Hubcap texture " << tex << " (" << w << "x" << h << ", " << static_cast<int>(mesh.sectors)
              << " wedges) smoothed as texture " << derived.id << ".\n";
    return derived.id;
#else
    (void)count; (void)index_type; (void)indices;
    return 0;
#endif
}

// LCS_DIAG_TYRE_MESH=1: the first draws with the tyre texture log their vertex layout (attribute
// names, formats) and the vertices they use (position, normal, texcoord, raw values).
void RenderBridge::diag_tyre_mesh(int32_t count, uint32_t index_type, const void* indices) {
    static int s_logged = 0;
    if (count <= 0) return;
    // Every distinct tyre mesh: the texcoord byte ranges it uses.
    {
        static std::set<uint64_t> s_seen;
        auto& at = get_program_attribs(m_bound_program);
        int32_t uv_loc = -1;
        if (auto it = m_programs.find(m_bound_program); it != m_programs.end()) {
            if (auto t = it->second.attrib_locations.find("in_texcoord"); t != it->second.attrib_locations.end()) uv_loc = t->second;
        }
        const GLBufferObject* eb = lookup_buffer_fast(m_bound_element_buffer);
        if (uv_loc >= 0 && uv_loc < 16 && at[uv_loc].enabled && eb && index_type == 0x1403) {
            const auto& ta = at[uv_loc];
            const uint64_t key = (static_cast<uint64_t>(ta.vbo_id) << 32) ^ reinterpret_cast<uint64_t>(indices);
            const GLBufferObject* vb = lookup_buffer_fast(ta.vbo_id);
            if (vb && s_seen.insert(key).second && s_seen.size() <= 24) {
                int umin = 255, umax = 0, vmin = 255, vmax = 0;
                const size_t first = reinterpret_cast<uint64_t>(indices);
                for (int32_t k = 0; k < count && first + (k + 1) * 2u <= eb->data.size(); ++k) {
                    uint16_t v = 0;
                    std::memcpy(&v, eb->data.data() + first + k * 2u, 2);
                    const size_t o = static_cast<size_t>(ta.pointer) + v * static_cast<size_t>(ta.stride);
                    if (o + 2u > vb->data.size()) continue;
                    umin = std::min<int>(umin, vb->data[o]); umax = std::max<int>(umax, vb->data[o]);
                    vmin = std::min<int>(vmin, vb->data[o + 1]); vmax = std::max<int>(vmax, vb->data[o + 1]);
                }
                std::cout << "[TyreMeshUV] vbo=" << ta.vbo_id << " first=" << first << " count=" << count << " u=" << umin
                          << ".." << umax << " v=" << vmin << ".." << vmax << "\n" << std::flush;
            }
        }
    }
    // Full dump of the first mesh: x, radius, angle, u, v of every vertex it uses (scratch/tyre_mesh.txt).
    // (every tyre mesh: scratch/tyre_mesh_<vbo>_<first>.txt, the first up to 24)
    static std::set<uint64_t> s_dumped_meshes;
    const uint64_t dump_key = (static_cast<uint64_t>(m_bound_element_buffer) << 40) ^ reinterpret_cast<uint64_t>(indices) ^ (static_cast<uint64_t>(count) << 24);
    const uint8_t dump_kind = m_tyre_textures[m_bound_textures[0]];
    if ((dump_kind == 1 || dump_kind == 2) && s_dumped_meshes.size() < 24 && s_dumped_meshes.insert(dump_key).second) {
        auto& at = get_program_attribs(m_bound_program);
        int32_t pl = -1, tl = -1;
        if (auto it = m_programs.find(m_bound_program); it != m_programs.end()) {
            if (auto f = it->second.attrib_locations.find("in_position"); f != it->second.attrib_locations.end()) pl = f->second;
            if (auto f = it->second.attrib_locations.find("in_texcoord"); f != it->second.attrib_locations.end()) tl = f->second;
        }
        const GLBufferObject* eb = lookup_buffer_fast(m_bound_element_buffer);
        const GLBufferObject* vb = (pl >= 0 && pl < 16) ? lookup_buffer_fast(at[pl].vbo_id) : nullptr;
        if (eb && vb && tl >= 0 && tl < 16 && index_type == 0x1403) {
            const size_t first = reinterpret_cast<uint64_t>(indices);
            const std::string path = "scratch/tyre_mesh_k" + std::to_string(dump_kind) + "_t" + std::to_string(m_bound_textures[0]) + "_" +
                                     std::to_string(at[pl].vbo_id) + "_" + std::to_string(first) + ".txt";
            if (FILE* f = std::fopen(path.c_str(), "w")) {
                float tp[4] = {};
                if (auto it = m_programs.find(m_bound_program); it != m_programs.end()) {
                    if (auto ul = it->second.uniform_locations.find("vc_ins_vec4_texture_params"); ul != it->second.uniform_locations.end()) {
                        uint32_t off = 0, sz = 0;
                        if (get_uniform_layout_offset(m_bound_program, ul->second, off, sz) && off + 16 <= it->second.uniform_staging.size())
                            std::memcpy(tp, it->second.uniform_staging.data() + off, sizeof(tp));
                    }
                }
                std::fprintf(f, "# texture_params %g %g %g %g count %d\n", tp[0], tp[1], tp[2], tp[3], count);
                std::fprintf(f, "# index v x r angle_deg u v\n");
                for (int32_t k = 0; k < count && first + (k + 1) * 2u <= eb->data.size(); ++k) {
                    uint16_t v = 0;
                    std::memcpy(&v, eb->data.data() + first + k * 2u, 2);
                    int16_t p[3];
                    std::memcpy(p, vb->data.data() + at[pl].pointer + v * at[pl].stride, 6);
                    const uint8_t* uv = vb->data.data() + at[tl].pointer + v * at[tl].stride;
                    const float r = std::sqrt(static_cast<float>(p[1]) * p[1] + static_cast<float>(p[2]) * p[2]);
                    const float a = std::atan2(static_cast<float>(p[2]), static_cast<float>(p[1])) * 57.29578f;
                    std::fprintf(f, "%d %u %d %.0f %.1f %u %u\n", k, v, p[0], r, a, uv[0], uv[1]);
                }
                std::fclose(f);
            }
        }
    }
    if (s_logged >= 3) return;
    ++s_logged;
    auto& attribs = get_program_attribs(m_bound_program);
    std::map<int32_t, std::string> names;
    if (auto it = m_programs.find(m_bound_program); it != m_programs.end()) {
        for (const auto& [n, loc] : it->second.attrib_locations) names[loc] = n;
        if (auto ul = it->second.uniform_locations.find("vc_ins_vec4_texture_params"); ul != it->second.uniform_locations.end()) {
            uint32_t off = 0, sz = 0;
            if (get_uniform_layout_offset(m_bound_program, ul->second, off, sz) && off + 16 <= it->second.uniform_staging.size()) {
                float tp[4];
                std::memcpy(tp, it->second.uniform_staging.data() + off, sizeof(tp));
                std::cout << "  texture_params=" << tp[0] << "," << tp[1] << "," << tp[2] << "," << tp[3] << "\n";
            }
        }
        if (s_logged == 1) {
            if (auto sh = m_shaders.find(it->second.vertex_shader); sh != m_shaders.end()) {
                size_t pos = 0;
                const std::string& src = sh->second.source;
                while (pos < src.size()) {
                    const size_t end = std::min(src.find('\n', pos), src.size());
                    const std::string line = src.substr(pos, end - pos);
                    if (line.find("texcoord") != std::string::npos || line.find("TexCoord") != std::string::npos ||
                        line.find("uv") != std::string::npos) {
                        std::cout << "  vs: " << line << "\n";
                    }
                    pos = end + 1;
                }
            }
        }
    }
    std::cout << "[TyreMesh] program=" << m_bound_program << " count=" << count << " index_type=0x" << std::hex
              << index_type << std::dec << " ebo=" << m_bound_element_buffer << " offset="
              << reinterpret_cast<uint64_t>(indices) << "\n";
    for (uint32_t i = 0; i < 16; ++i) {
        const auto& a = attribs[i];
        if (!a.enabled) continue;
        std::cout << "  attr " << i << " '" << names[static_cast<int32_t>(i)] << "' size=" << a.size << " type=0x"
                  << std::hex << a.type << std::dec << " norm=" << a.normalized << " stride=" << a.stride
                  << " off=" << a.pointer << " vbo=" << a.vbo_id << "\n";
    }
    const GLBufferObject* ebo = lookup_buffer_fast(m_bound_element_buffer);
    if (!ebo) return;
    const size_t isz = (index_type == 0x1405) ? 4u : (index_type == 0x1403 ? 2u : 1u);
    const size_t ioff = reinterpret_cast<uint64_t>(indices);
    std::vector<uint32_t> idx;
    for (int32_t k = 0; k < count && ioff + (k + 1) * isz <= ebo->data.size(); ++k) {
        uint32_t v = 0;
        std::memcpy(&v, ebo->data.data() + ioff + k * isz, isz);
        idx.push_back(v);
    }
    std::cout << "  indices:";
    for (size_t k = 0; k < std::min<size_t>(idx.size(), 48); ++k) std::cout << " " << idx[k];
    std::cout << "\n";
    std::set<uint32_t> uniq(idx.begin(), idx.end());
    int shown = 0;
    for (uint32_t v : uniq) {
        if (++shown > 40) break;
        std::cout << "  v" << v << ":";
        for (uint32_t i = 0; i < 16; ++i) {
            const auto& a = attribs[i];
            if (!a.enabled || !a.vbo_id) continue;
            const GLBufferObject* vb = lookup_buffer_fast(a.vbo_id);
            if (!vb) continue;
            const size_t comp = (a.type == 0x1406 || a.type == 0x1404 || a.type == 0x1405) ? 4u
                                : (a.type == 0x1402 || a.type == 0x1403) ? 2u : 1u;
            const size_t stride = a.stride ? static_cast<size_t>(a.stride) : comp * static_cast<size_t>(a.size);
            const size_t base = static_cast<size_t>(a.pointer) + v * stride;
            std::cout << " [" << i << "]";
            for (int32_t c = 0; c < a.size; ++c) {
                const size_t o = base + c * comp;
                if (o + comp > vb->data.size()) break;
                const uint8_t* p = vb->data.data() + o;
                if (a.type == 0x1406) { float f; std::memcpy(&f, p, 4); std::cout << " " << f; }
                else if (a.type == 0x1402) { int16_t s; std::memcpy(&s, p, 2); std::cout << " " << s; }
                else if (a.type == 0x1403) { uint16_t s; std::memcpy(&s, p, 2); std::cout << " " << s; }
                else if (a.type == 0x1400) { std::cout << " " << static_cast<int>(static_cast<int8_t>(*p)); }
                else { std::cout << " " << static_cast<int>(*p); }
            }
        }
        std::cout << "\n";
    }
    std::cout << std::flush;
}

void RenderBridge::set_texture_stochastic(uint32_t tex_id, bool enabled) {
#if defined(LCS_HAS_GPU_BACKEND)
    gfx::set_texture_stochastic(tex_id, enabled);
#else
    (void)tex_id; (void)enabled;
#endif
}

void RenderBridge::set_stochastic_mode(int mode) {
#if defined(LCS_HAS_GPU_BACKEND)
    gfx::set_stochastic_mode(mode);
#else
    (void)mode;
#endif
}

void RenderBridge::set_anisotropy(int max_anisotropy) {
#if defined(LCS_HAS_GPU_BACKEND)
    gfx::set_anisotropy(max_anisotropy);
#else
    (void)max_anisotropy;
#endif
}

void RenderBridge::set_scene_quality(int msaa, int scale, int upscaler, int quality, float sharpness) {
#if defined(LCS_HAS_GPU_BACKEND)
    gfx::set_scene_quality(msaa, scale, upscaler, quality, sharpness);
#else
    (void)msaa;
    (void)scale;
#endif
}

void RenderBridge::queue_ps2_post_process(const Ps2PostProcessParams& params) {
    std::lock_guard<std::mutex> lock(m_ps2_mutex);
    const bool prev_reset = m_pending_ps2_params.reset_history;
    m_pending_ps2_params = params;
    if (prev_reset && params.enabled) {
        m_pending_ps2_params.reset_history = true;
    }
    m_has_pending_ps2_params = params.enabled || params.scene_done;
}

void RenderBridge::flush_pending_ps2_post_process() {
    if (m_bound_fbo != 0) {
        return;
    }
    Ps2PostProcessParams params{};
    {
        std::lock_guard<std::mutex> lock(m_ps2_mutex);
        if (!m_has_pending_ps2_params || m_ps2_applied_this_frame) {
            return;
        }
        params = m_pending_ps2_params;
        m_pending_ps2_params.reset_history = false;
        m_ps2_applied_this_frame = true;
    }
    apply_ps2_post_process(params);
}

void RenderBridge::gl_flush() {
    flush_pending_ps2_post_process();
}

void RenderBridge::apply_ps2_post_process(const Ps2PostProcessParams& params) {
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::apply_ps2_post_process(params);
    }
#else
    (void)params;
#endif
}

uint32_t RenderBridge::egl_swap_interval(uint64_t dpy, int32_t interval) {
    (void)dpy;
    m_swap_interval = interval;
    return 1;
}

uint32_t RenderBridge::egl_query_surface(uint64_t dpy, uint64_t surface,
                                         int32_t attribute, int32_t* value) {
    (void)dpy;
    (void)surface;
    if (!value) return 0;

    switch (attribute) {
        case 0x3057: *value = static_cast<int32_t>(m_guest_width > 0 ? m_guest_width : m_width); break;
        case 0x3056: *value = static_cast<int32_t>(m_guest_height > 0 ? m_guest_height : m_height); break;
        default:     *value = 0; break;
    }
    return 1;
}

uint32_t RenderBridge::egl_destroy_surface(uint64_t dpy, uint64_t surface) {
    (void)dpy;
    if (m_current_draw_surface == surface) m_current_draw_surface = 0;
    if (m_current_read_surface == surface) m_current_read_surface = 0;
    return 1;
}

uint32_t RenderBridge::egl_destroy_context(uint64_t dpy, uint64_t ctx) {
    (void)dpy;
    if (m_current_context == ctx) m_current_context = 0;
    return 1;
}

uint32_t RenderBridge::egl_get_error() {
    uint32_t err = m_last_error;
    m_last_error = 0x3000;
    return err;
}

// ---------------------------------------------------------------------------
// GLES State & Resource Bridge
// ---------------------------------------------------------------------------

void RenderBridge::gl_viewport(int32_t x, int32_t y, int32_t width, int32_t height) {
    m_viewport[0] = x;
    m_viewport[1] = y;
    m_viewport[2] = width;
    m_viewport[3] = height;
#if defined(LCS_HAS_GPU_BACKEND)
    if (gfx::is_initialized()) {
        if (m_bound_fbo != 0) {
            uint32_t fbo_h = static_cast<uint32_t>(std::max(1, height));
            auto fit = m_framebuffers.find(m_bound_fbo);
            if (fit != m_framebuffers.end() && fit->second.height > 0) {
                fbo_h = fit->second.height;
            }
            float eff_x = static_cast<float>(x);
            float eff_y = static_cast<float>(y);
            float eff_w = static_cast<float>(std::max(1, width));
            float eff_h = static_cast<float>(std::max(1, height));
            float top_y = static_cast<float>(static_cast<int32_t>(fbo_h)) - (eff_y + eff_h);
            gfx::set_viewport(eff_x, top_y, eff_w, eff_h, 0.0f, 1.0f);
            return;
        }

        float eff_x = static_cast<float>(x);
        float eff_y = static_cast<float>(y);
        float eff_w = static_cast<float>(std::max(1, width));
        float eff_h = static_cast<float>(std::max(1, height));

        // Scale uniformly preserving guest aspect ratio (centered if surface aspect differs).
        if (m_guest_width > 0 && m_guest_height > 0 &&
            (m_width != m_guest_width || m_height != m_guest_height) &&
            static_cast<uint32_t>(width) <= m_guest_width + 1 &&
            static_cast<uint32_t>(height) <= m_guest_height + 1) {
            float scale = 1.0f, off_x = 0.0f, off_y = 0.0f, fit_w = 0.0f, fit_h = 0.0f;
            compute_guest_transform(scale, off_x, off_y, fit_w, fit_h);
            eff_x = off_x + eff_x * scale;
            eff_y = off_y + eff_y * scale;
            eff_w *= scale;
            eff_h *= scale;
        }

        // Flip Y from GL bottom-left to D3D12 top-left.
        float top_y = static_cast<float>(static_cast<int32_t>(m_height)) - (eff_y + eff_h);
        gfx::set_viewport(eff_x, top_y, eff_w, eff_h, 0.0f, 1.0f);
    }
#endif
}

void RenderBridge::gl_scissor(int32_t x, int32_t y, int32_t width, int32_t height) {
    m_scissor[0] = x;
    m_scissor[1] = y;
    m_scissor[2] = width;
    m_scissor[3] = height;
#if defined(LCS_HAS_GPU_BACKEND)
    if (gfx::is_initialized()) {
        if (m_bound_fbo != 0) {
            uint32_t fbo_h = static_cast<uint32_t>(std::max(1, height));
            auto fit = m_framebuffers.find(m_bound_fbo);
            if (fit != m_framebuffers.end() && fit->second.height > 0) {
                fbo_h = fit->second.height;
            }
            int32_t top_y = static_cast<int32_t>(fbo_h) - (y + std::max(0, height));
            gfx::set_scissor(x, top_y,
                                     static_cast<uint32_t>(std::max(0, width)),
                                     static_cast<uint32_t>(std::max(0, height)));
            return;
        }

        float eff_x = static_cast<float>(x);
        float eff_y = static_cast<float>(y);
        float eff_w = static_cast<float>(std::max(0, width));
        float eff_h = static_cast<float>(std::max(0, height));

        if (m_guest_width > 0 && m_guest_height > 0 &&
            (m_width != m_guest_width || m_height != m_guest_height) &&
            static_cast<uint32_t>(width) <= m_guest_width + 1 &&
            static_cast<uint32_t>(height) <= m_guest_height + 1) {
            float scale = 1.0f, off_x = 0.0f, off_y = 0.0f, fit_w = 0.0f, fit_h = 0.0f;
            compute_guest_transform(scale, off_x, off_y, fit_w, fit_h);
            eff_x = off_x + eff_x * scale;
            eff_y = off_y + eff_y * scale;
            eff_w *= scale;
            eff_h *= scale;
        }

        int32_t top_y = static_cast<int32_t>(m_height) - static_cast<int32_t>(std::round(eff_y + eff_h));
        gfx::set_scissor(static_cast<int32_t>(std::round(eff_x)), top_y,
                                 static_cast<uint32_t>(std::max(0.0f, std::round(eff_w))),
                                 static_cast<uint32_t>(std::max(0.0f, std::round(eff_h))));
    }
#endif
}

void RenderBridge::gl_clear_color(float r, float g, float b, float a) {
    m_clear_color[0] = r;
    m_clear_color[1] = g;
    m_clear_color[2] = b;
    m_clear_color[3] = a;
}

void RenderBridge::gl_clear_depth(float depth) {
    m_clear_depth = depth;
}

void RenderBridge::gl_clear_stencil(int32_t stencil) {
    m_clear_stencil = stencil;
}

void RenderBridge::gl_clear(uint32_t mask) {
#if defined(LCS_HAS_GPU_BACKEND)
    if (gfx::is_initialized()) {
        float clear_rgba[4] = {m_clear_color[0], m_clear_color[1], m_clear_color[2], m_clear_color[3]};
        if (m_loading_black_clear && (mask & kGLColorBufferBit) != 0 &&
            clear_rgba[0] < 0.25f && clear_rgba[1] < 0.25f && clear_rgba[2] < 0.25f) {
            clear_rgba[0] = 0.0f;
            clear_rgba[1] = 0.0f;
            clear_rgba[2] = 0.0f;
            clear_rgba[3] = 1.0f;
        }
        gfx::clear_targets(
            (mask & kGLColorBufferBit) != 0, clear_rgba,
            (mask & kGLDepthBufferBit) != 0, m_clear_depth,
            (mask & kGLStencilBufferBit) != 0, static_cast<uint8_t>(m_clear_stencil & 0xFF)
        );
    }
#else
    (void)mask;
#endif
}

uint32_t RenderBridge::gl_create_shader(uint32_t type) {
    std::lock_guard<std::mutex> lock(m_mutex);
    uint32_t id = m_next_shader_id++;
    GLShaderObject obj;
    obj.id = id;
    obj.type = type;
    m_shaders[id] = std::move(obj);
    return id;
}

void RenderBridge::gl_delete_shader(uint32_t shader) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_shaders.erase(shader);
}

void RenderBridge::gl_shader_source(uint32_t shader, int32_t count,
                                    const char* const* strings, const int32_t* lengths) {
    if (!strings || count <= 0) return;
    std::string combined;
    for (int32_t i = 0; i < count; i++) {
        if (!strings[i]) continue;
        if (lengths && lengths[i] >= 0) {
            combined.append(strings[i], static_cast<size_t>(lengths[i]));
        } else {
            combined.append(strings[i]);
        }
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& [from, to] : m_shader_rewrites) {
        for (size_t pos = combined.find(from); pos != std::string::npos; pos = combined.find(from, pos + to.size())) {
            combined.replace(pos, from.size(), to);
        }
    }
    auto it = m_shaders.find(shader);
    if (it != m_shaders.end()) {
        it->second.source = std::move(combined);
    }
}

void RenderBridge::add_shader_source_rewrite(std::string from, std::string to) {
    if (from.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_shader_rewrites.emplace_back(std::move(from), std::move(to));
}

void RenderBridge::gl_compile_shader(uint32_t shader) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_shaders.find(shader);
    if (it != m_shaders.end()) {
        it->second.preprocessed = preprocess_glsl(it->second.source);
        it->second.compiled = true;
    }
}

uint32_t RenderBridge::gl_create_program() {
    std::lock_guard<std::mutex> lock(m_mutex);
    uint32_t id = m_next_program_id++;
    GLProgramObject prog;
    prog.id = id;
    m_programs[id] = std::move(prog);
    return id;
}

void RenderBridge::gl_delete_program(uint32_t program) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_programs.erase(program);
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::unregister_program(program);
    }
#endif
}

void RenderBridge::gl_attach_shader(uint32_t program, uint32_t shader) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto pit = m_programs.find(program);
    auto sit = m_shaders.find(shader);
    if (pit == m_programs.end() || sit == m_shaders.end()) return;
    if (sit->second.type == 0x8B31) {
        pit->second.vertex_shader = shader;
    } else if (sit->second.type == 0x8B30) {
        pit->second.fragment_shader = shader;
    }
}

void RenderBridge::gl_bind_attrib_location(uint32_t program, uint32_t index, const char* name) {
    if (!name) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_programs.find(program);
    if (it != m_programs.end()) {
        it->second.attrib_locations[name] = static_cast<int32_t>(index);
    }
}

void RenderBridge::gl_link_program(uint32_t program) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_programs.find(program);
    if (it == m_programs.end()) return;
    auto& prog = it->second;
    prog.active_attribs.clear();
    prog.active_uniforms.clear();
    prog.uniform_locations.clear();
    prog.next_uniform_loc = 1;

    auto vs_it = m_shaders.find(prog.vertex_shader);
    auto fs_it = m_shaders.find(prog.fragment_shader);

    std::unordered_map<std::string, bool> seen_uniforms;
    auto add_uniforms = [&](const std::vector<ShaderVariableInfo>& list) {
        for (const auto& u : list) {
            if (!seen_uniforms[u.name]) {
                seen_uniforms[u.name] = true;
                prog.uniform_locations[u.name] = prog.next_uniform_loc++;
                prog.active_uniforms.push_back(u);
            }
        }
    };

    if (vs_it != m_shaders.end()) {
        if (vs_it->second.preprocessed.empty() && !vs_it->second.source.empty()) {
            vs_it->second.preprocessed = preprocess_glsl(vs_it->second.source);
        }
        ShaderReflection vs_refl = reflect_glsl(vs_it->second.preprocessed);
        for (const auto& attr : vs_refl.attributes) {
            if (prog.attrib_locations.find(attr.name) == prog.attrib_locations.end()) {
                while (true) {
                    int32_t candidate = prog.next_attrib_loc++;
                    bool used = false;
                    for (const auto& [k, v] : prog.attrib_locations) {
                        if (v == candidate) { used = true; break; }
                    }
                    if (!used) {
                        prog.attrib_locations[attr.name] = candidate;
                        break;
                    }
                }
            }
            prog.active_attribs.push_back(attr);
        }
        add_uniforms(vs_refl.uniforms);
    }

    if (fs_it != m_shaders.end()) {
        if (fs_it->second.preprocessed.empty() && !fs_it->second.source.empty()) {
            fs_it->second.preprocessed = preprocess_glsl(fs_it->second.source);
        }
        ShaderReflection fs_refl = reflect_glsl(fs_it->second.preprocessed);
        add_uniforms(fs_refl.uniforms);
    }

    prog.uniform_layout.clear();
    prog.uniform_staging.clear();
    prog.loc_to_member.clear();
    for (uint32_t u = 0; u < 8; u++) prog.sampler_units[u] = u;

    if (vs_it != m_shaders.end() && fs_it != m_shaders.end() &&
        !vs_it->second.preprocessed.empty() && !fs_it->second.preprocessed.empty()) {
        TranslatedProgramHLSL translated = translate_program_to_hlsl(
            vs_it->second.preprocessed, fs_it->second.preprocessed, prog.attrib_locations);
        prog.uniform_layout = translated.uniforms;
        prog.uniform_staging.assign(translated.cbuffer_size, 0);
        for (size_t i = 0; i < prog.uniform_layout.size(); i++) {
            const auto& m = prog.uniform_layout[i];
            auto lit = prog.uniform_locations.find(m.name);
            int32_t loc = -1;
            if (lit != prog.uniform_locations.end()) {
                loc = lit->second;
            } else {
                loc = prog.next_uniform_loc++;
                prog.uniform_locations[m.name] = loc;
            }
            prog.loc_to_member[loc] = i;
        }
        int32_t max_loc = 0;
        for (const auto& kv : prog.loc_to_member) {
            if (kv.first > max_loc) max_loc = kv.first;
        }
        prog.loc_to_member_vec.assign(static_cast<size_t>(max_loc) + 1, -1);
        prog.texture_params_off = -1;
        prog.world_off = prog.view_off = prog.proj_off = prog.skin_bones_off = -1;
        prog.light0_dir_off = prog.light0_col_off = prog.ambient_off = -1;
        bool fogged = false;
        for (const auto& m : prog.uniform_layout) {
            if (m.is_sampler) continue;
            const int32_t off = static_cast<int32_t>(m.byte_offset);
            if (m.name == "vc_ins_mat4_transform") prog.world_off = off;
            else if (m.name == "vc_ins_vec4_texture_params") prog.texture_params_off = off;
            else if (m.name == "vc_scn_mat4_view") prog.view_off = off;
            else if (m.name == "vc_scn_mat4_projection") prog.proj_off = off;
            else if (m.name == "vc_ins_mat4_transforms") prog.skin_bones_off = off;
            else if (m.name == "vc_scn_vec4_light0_dir") prog.light0_dir_off = off;
            else if (m.name == "vc_scn_vec4_light0_col") prog.light0_col_off = off;
            else if (m.name == "vc_scn_vec4_ambient_colour") prog.ambient_off = off;
            else if (m.name == "vc_scn_vec4_fog_parameters") fogged = true;
        }
        if (!fogged || prog.world_off < 0 || prog.view_off < 0 || prog.proj_off < 0) {
            prog.skin_bones_off = -1;  // the shadow casters' skinned program has no fog
        }
        // LCS_DIAG_THUMBS=1: the uniforms of the skinned programs (bone palettes)
        static const bool s_diag_skin = std::getenv("LCS_DIAG_THUMBS") != nullptr;
        if (s_diag_skin) {
            bool has_bones = false;
            for (const auto& m : prog.uniform_layout) {
                std::string l = m.name;
                for (auto& ch : l) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (l.find("bone") != std::string::npos) has_bones = true;
            }
            if (has_bones || std::getenv("LCS_DIAG_THUMBS")[0] == '2') {
                std::cout << "  [SkinProgram] " << prog.id << ":";
                for (const auto& m : prog.uniform_layout) std::cout << " " << m.name << "@" << m.byte_offset << "+" << m.byte_size;
                std::cout << std::endl;
            }
        }
        prog.fog_params_loc = -1;
        uint32_t compact_end = 16u;
        for (const auto& m : prog.uniform_layout) {
            if (!m.is_sampler && m.array_size <= 8) {
                compact_end = std::max(compact_end, m.byte_offset + m.byte_size);
            }
        }
        prog.uniform_compact_bytes = std::min<uint32_t>(
            static_cast<uint32_t>(prog.uniform_staging.size()), compact_end);
        for (const auto& kv : prog.loc_to_member) {
            if (kv.first >= 0) {
                prog.loc_to_member_vec[kv.first] = static_cast<int32_t>(kv.second);
                if (prog.uniform_layout[kv.second].name == "vc_scn_vec4_fog_parameters") {
                    prog.fog_params_loc = kv.first;
                }
            }
        }
        prog.uniform_version++;
#if defined(LCS_HAS_GPU_BACKEND)
        if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
            if (!gfx::register_program(program, translated)) {
                std::cerr << "[RenderBridge] D3D12 program translation/compile failed for program "
                          << program << "\n";
            }
        }
#endif
    }

    prog.linked = true;
    if (m_bound_program == program) {
        m_cached_prog_id = program;
        m_cached_prog = &prog;
    }
}

void RenderBridge::gl_use_program(uint32_t program) {
    m_bound_program = program;
    if (program == 0) {
        m_cached_prog_id = 0;
        m_cached_prog = nullptr;
    } else if (m_cached_prog_id != program) {
        auto it = m_programs.find(program);
        if (it != m_programs.end()) {
            m_cached_prog_id = program;
            m_cached_prog = &it->second;
        } else {
            m_cached_prog_id = 0;
            m_cached_prog = nullptr;
        }
    }
}

void RenderBridge::gl_get_programiv(uint32_t program, uint32_t pname, int32_t* params) {
    if (!params) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_programs.find(program);
    if (it == m_programs.end()) {
        *params = 0;
        return;
    }
    const auto& prog = it->second;
    switch (pname) {
        case 0x8B82: // GL_LINK_STATUS
            *params = prog.linked ? 1 : 0;
            break;
        case 0x8B86: // GL_ACTIVE_UNIFORMS
            *params = static_cast<int32_t>(prog.active_uniforms.size());
            break;
        case 0x8B87: { // GL_ACTIVE_UNIFORM_MAX_LENGTH
            size_t max_len = 0;
            for (const auto& u : prog.active_uniforms) {
                max_len = std::max(max_len, u.name.size() + 1);
            }
            *params = static_cast<int32_t>(max_len);
            break;
        }
        case 0x8B89: // GL_ACTIVE_ATTRIBUTES
            *params = static_cast<int32_t>(prog.active_attribs.size());
            break;
        case 0x8B8A: { // GL_ACTIVE_ATTRIBUTE_MAX_LENGTH
            size_t max_len = 0;
            for (const auto& a : prog.active_attribs) {
                max_len = std::max(max_len, a.name.size() + 1);
            }
            *params = static_cast<int32_t>(max_len);
            break;
        }
        default:
            *params = 0;
            break;
    }
}

void RenderBridge::gl_get_active_attrib(uint32_t program, uint32_t index, int32_t buf_size,
                                        int32_t* length, int32_t* size, uint32_t* type, char* name) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_programs.find(program);
    if (it == m_programs.end() || index >= it->second.active_attribs.size()) {
        if (length) *length = 0;
        if (name && buf_size > 0) name[0] = '\0';
        return;
    }
    const auto& var = it->second.active_attribs[index];
    if (size) *size = var.array_size;
    if (type) *type = var.gl_type;
    if (name && buf_size > 0) {
        int32_t copy_len = std::min(static_cast<int32_t>(var.name.size()), buf_size - 1);
        if (copy_len > 0) std::memcpy(name, var.name.data(), static_cast<size_t>(copy_len));
        name[copy_len] = '\0';
        if (length) *length = copy_len;
    } else if (length) {
        *length = 0;
    }
}

void RenderBridge::gl_get_active_uniform(uint32_t program, uint32_t index, int32_t buf_size,
                                         int32_t* length, int32_t* size, uint32_t* type, char* name) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_programs.find(program);
    if (it == m_programs.end() || index >= it->second.active_uniforms.size()) {
        if (length) *length = 0;
        if (name && buf_size > 0) name[0] = '\0';
        return;
    }
    const auto& var = it->second.active_uniforms[index];
    if (size) *size = var.array_size;
    if (type) *type = var.gl_type;
    if (name && buf_size > 0) {
        std::string full_name = (var.array_size > 1) ? (var.name + "[0]") : var.name;
        int32_t copy_len = std::min(static_cast<int32_t>(full_name.size()), buf_size - 1);
        if (copy_len > 0) std::memcpy(name, full_name.data(), static_cast<size_t>(copy_len));
        name[copy_len] = '\0';
        if (length) *length = copy_len;
    } else if (length) {
        *length = 0;
    }
}

int32_t RenderBridge::gl_get_attrib_location(uint32_t program, const char* name) {
    if (!name) return -1;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_programs.find(program);
    if (it == m_programs.end()) return -1;
    auto ait = it->second.attrib_locations.find(name);
    if (ait != it->second.attrib_locations.end()) return ait->second;
    return -1;
}

int32_t RenderBridge::gl_get_uniform_location(uint32_t program, const char* name) {
    if (!name) return -1;
    std::string key(name);
    size_t lbr = key.find('[');
    int32_t elem_offset = 0;
    if (lbr != std::string::npos) {
        elem_offset = static_cast<int32_t>(std::strtol(key.c_str() + lbr + 1, nullptr, 10));
        key = key.substr(0, lbr);
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_programs.find(program);
    if (it == m_programs.end()) return -1;
    auto uit = it->second.uniform_locations.find(key);
    int32_t ret = -1;
    if (uit != it->second.uniform_locations.end()) {
        ret = uit->second + (elem_offset > 0 ? elem_offset * 1000 : 0);
    }
    return ret;
}

void RenderBridge::gl_gen_buffers(int32_t n, uint32_t* buffers) {
    if (!buffers || n <= 0) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (int32_t i = 0; i < n; i++) {
        uint32_t id = m_next_buffer_id++;
        buffers[i] = id;
        GLBufferObject buf;
        buf.id = id;
        auto [ins_it, inserted] = m_buffers.emplace(id, std::move(buf));
        if (id < kDenseBufferIdLimit) {
            if (id >= m_buffer_ptrs.size()) m_buffer_ptrs.resize(static_cast<size_t>(id) + 64u, nullptr);
            m_buffer_ptrs[id] = &ins_it->second;
        }
    }
}

void RenderBridge::gl_delete_buffers(int32_t n, const uint32_t* buffers) {
    if (!buffers || n <= 0) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (int32_t i = 0; i < n; i++) {
        const uint32_t id = buffers[i];
        if (id < m_buffer_ptrs.size()) {
            m_buffer_ptrs[id] = nullptr;
        }
        m_buffers.erase(id);
#if defined(LCS_HAS_GPU_BACKEND)
        if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
            gfx::notify_buffer_deleted(id);
        }
#endif
    }
    ++m_buffer_delete_epoch;
    ++m_buffer_table_epoch;
}

void RenderBridge::gl_bind_buffer(uint32_t target, uint32_t buffer) {
    if (target == kGLArrayBuffer) {
        m_bound_array_buffer = buffer;
    } else if (target == kGLElementArrayBuffer) {
        if (m_bound_element_buffer != buffer) {
            m_bound_element_buffer = buffer;
            auto& vao = m_vaos[m_bound_vao];
            vao.element_buffer = buffer;
            vao.cached_valid = false;
        }
    }
}

void RenderBridge::gl_buffer_data(uint32_t target, ptrdiff_t size, const void* data, uint32_t usage) {
    if (size < 0) return;
    uint32_t id = (target == kGLElementArrayBuffer) ? m_bound_element_buffer : m_bound_array_buffer;
    if (id == 0) return;
    GLBufferObject* bp = lookup_buffer_fast(id);
    if (!bp) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto& buf = m_buffers[id];
        if (id < kDenseBufferIdLimit) {
            if (id >= m_buffer_ptrs.size()) m_buffer_ptrs.resize(static_cast<size_t>(id) + 64u, nullptr);
            m_buffer_ptrs[id] = &buf;
        }
        bp = &buf;
        ++m_buffer_table_epoch;
    }
    bp->id = id;
    bp->target = target;
    bp->usage = usage;
    bp->data.resize(static_cast<size_t>(size));
    if (data && size > 0) {
        lcs::cpu::DynarmicCore::read_guest_memory(
            reinterpret_cast<uint64_t>(data), bp->data.data(), static_cast<size_t>(size));
    }
    bp->version++;
    if (bp->mutations < 1000u) bp->mutations++;
}

void RenderBridge::gl_buffer_sub_data(uint32_t target, ptrdiff_t offset, ptrdiff_t size, const void* data) {
    if (offset < 0 || size <= 0 || !data) return;
    uint32_t id = (target == kGLElementArrayBuffer) ? m_bound_element_buffer : m_bound_array_buffer;
    if (id == 0) return;
    GLBufferObject* bp = lookup_buffer_fast(id);
    if (!bp) return;
    const size_t end = static_cast<size_t>(offset) + static_cast<size_t>(size);
    if (end <= bp->data.size()) {
        lcs::cpu::DynarmicCore::read_guest_memory(
            reinterpret_cast<uint64_t>(data), bp->data.data() + offset, static_cast<size_t>(size));
        bp->version++;
        if (bp->mutations < 1000u) bp->mutations++;
    }
}

void RenderBridge::gl_gen_textures(int32_t n, uint32_t* textures) {
    if (!textures || n <= 0) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (int32_t i = 0; i < n; i++) {
        uint32_t id = m_next_texture_id++;
        textures[i] = id;
        GLTextureObject tex;
        tex.id = id;
        m_textures[id] = std::move(tex);
    }
}

void RenderBridge::gl_delete_textures(int32_t n, const uint32_t* textures) {
    if (!textures || n <= 0) return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (int32_t i = 0; i < n; i++) {
            m_textures.erase(textures[i]);
        }
    }
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        for (int32_t i = 0; i < n; i++) {
            gfx::delete_texture(textures[i]);
        }
    }
#endif
}

void RenderBridge::gl_active_texture(uint32_t texture) {
    if (texture >= kGLTexture0 && texture < kGLTexture0 + 16) {
        m_active_tex_unit = texture - kGLTexture0;
    }
}

void RenderBridge::gl_bind_texture(uint32_t target, uint32_t texture) {
    if (target == 0x0DE1) { // GL_TEXTURE_2D
        m_bound_texture_2d = texture;
    }
    m_bound_textures[m_active_tex_unit] = texture;
}

void RenderBridge::gl_tex_image_2d(uint32_t target, int32_t level, int32_t internal_format,
                                   int32_t width, int32_t height, int32_t border,
                                   uint32_t format, uint32_t type, const void* pixels) {
    (void)border;
    if (level != 0 || width <= 0 || height <= 0) {
        return;
    }
    uint32_t id = m_bound_textures[m_active_tex_unit];
    if (id == 0) {
        return;
    }

    bool want_mips = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto& tex = m_textures[id];
        want_mips = wants_mip_chain(tex.min_filter);
        tex.id = id;
        tex.target = target;
        tex.width = static_cast<uint32_t>(width);
        tex.height = static_cast<uint32_t>(height);
        tex.internal_format = static_cast<uint32_t>(internal_format);
        tex.format = format;
        tex.type = type;
        if (pixels && m_backend != gfx::active_backend()) {
            size_t bpp = estimate_pixel_bytes(format, type);
            size_t total = static_cast<size_t>(width) * static_cast<size_t>(height) * bpp;
            tex.pixels.resize(total);
            std::memcpy(tex.pixels.data(), pixels, total);
        } else if (m_backend == gfx::active_backend() && !tex.pixels.empty()) {
            std::vector<uint8_t>().swap(tex.pixels);
        }
    }
    const bool tex_audit = (std::getenv("LCS_DIAG_AUDIT") != nullptr);
    const auto t_start = tex_audit ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    uint64_t d3d_ns = 0;
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        uint32_t eff_fmt = (format != 0) ? format : static_cast<uint32_t>(internal_format);
        const auto td0 = tex_audit ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        gfx::upload_texture(id, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                    eff_fmt, type, pixels, want_mips);
        if (tex_audit) {
            d3d_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - td0).count());
        }
    }
#endif
    static auto s_last_pump = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - s_last_pump >= std::chrono::milliseconds(40)) {
        s_last_pump = now;
        pump_loading_events();
    }
    if (tex_audit) {
        g_tmp_gltex_calls.fetch_add(1, std::memory_order_relaxed);
        g_tmp_gltex_d3d_ns.fetch_add(d3d_ns, std::memory_order_relaxed);
        g_tmp_gltex_tot_ns.fetch_add(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t_start).count()),
            std::memory_order_relaxed);
    }
}

bool RenderBridge::has_texture(uint32_t tex_id) const {
    if (tex_id == 0) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_textures.find(tex_id) != m_textures.end();
}

void RenderBridge::replace_texture_rgba8(uint32_t tex_id, uint32_t width, uint32_t height, const void* rgba_pixels) {
    if (tex_id == 0 || width == 0 || height == 0 || !rgba_pixels) return;
    constexpr uint32_t kGlRgba = 0x1908u;
    constexpr uint32_t kGlUnsignedByte = 0x1401u;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_textures.find(tex_id);
        if (it == m_textures.end()) return;
        auto& tex = it->second;
        tex.width = width;
        tex.height = height;
        tex.internal_format = kGlRgba;
        tex.format = kGlRgba;
        tex.type = kGlUnsignedByte;
        if (m_backend != gfx::active_backend()) {
            const size_t total = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
            tex.pixels.resize(total);
            std::memcpy(tex.pixels.data(), rgba_pixels, total);
        }
    }
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::upload_texture(tex_id, width, height, kGlRgba, kGlUnsignedByte, rgba_pixels);
    }
#endif
}

void RenderBridge::gl_tex_sub_image_2d(uint32_t target, int32_t level, int32_t xoffset, int32_t yoffset,
                                       int32_t width, int32_t height, uint32_t format, uint32_t type,
                                       const void* pixels) {
    (void)target;
    if (level != 0 || width <= 0 || height <= 0 || !pixels) return;
    uint32_t id = m_bound_textures[m_active_tex_unit];
    if (id == 0) return;

    if (m_backend != gfx::active_backend()) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_textures.find(id);
        if (it != m_textures.end()) {
            auto& tex = it->second;
            size_t bpp = estimate_pixel_bytes(format, type);
            size_t row_bytes = static_cast<size_t>(width) * bpp;
            size_t tex_row_bytes = static_cast<size_t>(tex.width) * bpp;
            if (xoffset >= 0 && yoffset >= 0 &&
                static_cast<uint32_t>(xoffset + width) <= tex.width &&
                static_cast<uint32_t>(yoffset + height) <= tex.height) {
                if (tex.pixels.size() < static_cast<size_t>(tex.height) * tex_row_bytes) {
                    tex.pixels.resize(static_cast<size_t>(tex.height) * tex_row_bytes, 0);
                }
                const uint8_t* src = static_cast<const uint8_t*>(pixels);
                for (int32_t row = 0; row < height; row++) {
                    size_t dst_off = static_cast<size_t>(yoffset + row) * tex_row_bytes +
                                     static_cast<size_t>(xoffset) * bpp;
                    std::memcpy(tex.pixels.data() + dst_off,
                                src + static_cast<size_t>(row) * row_bytes, row_bytes);
                }
            }
        }
    }
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::update_texture_sub(id, xoffset, yoffset,
                                        static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                        format, type, pixels);
    }
#endif
}

void RenderBridge::gl_compressed_tex_image_2d(uint32_t target, int32_t level, uint32_t internal_format,
                                              int32_t width, int32_t height, int32_t border,
                                              int32_t image_size, const void* data) {
    if (level != 0 || width <= 0 || height <= 0 || !data) return;

    // LCS_DIAG_TEXDUMP_ID=gl name (from LCS_DIAG_TEXNAMES): write that texture's level 0 to
    // scratch/texdump_<id>.ppm.
    static const uint32_t s_dump_id = [] {
        const char* e = std::getenv("LCS_DIAG_TEXDUMP_ID");
        return e ? static_cast<uint32_t>(std::strtoul(e, nullptr, 10)) : 0u;
    }();
    if (s_dump_id != 0 && m_bound_textures[m_active_tex_unit] == s_dump_id) {
        std::vector<uint8_t> px;
        if (decode_compressed_to_rgba8(internal_format, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                       image_size, data, px)) {
            const std::string path = "scratch/texdump_" + std::to_string(s_dump_id) + ".ppm";
            if (FILE* f = std::fopen(path.c_str(), "wb")) {
                std::fprintf(f, "P6\n%d %d\n255\n", width, height);
                for (size_t i = 0; i + 3 < px.size(); i += 4) std::fwrite(&px[i], 1, 3, f);
                std::fclose(f);
                std::cout << "[TexDump] " << path << " fmt=0x" << std::hex << internal_format << std::dec << "\n";
            }
        }
    }

    // A texture reworked at load (set_upload_filter) takes the synchronous path below.
    const UploadFilter upload_filter = t_upload_filter;

#if defined(LCS_HAS_GPU_BACKEND)
    // Asynchronous path: copy the payload, decode on the texture pipeline's workers.
    if (m_backend == gfx::active_backend() && gfx::is_initialized() &&
        TexturePipeline::instance().enabled() && upload_filter == UploadFilter::None) {
        const uint32_t id = m_bound_textures[m_active_tex_unit];
        if (id == 0) return;
        bool want_mips = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto it = m_textures.find(id);
            want_mips = (it != m_textures.end()) && wants_mip_chain(it->second.min_filter);
        }
        auto job = TexturePipeline::instance().submit(internal_format, static_cast<uint32_t>(width),
                                                      static_cast<uint32_t>(height), image_size, data, want_mips);
        if (job) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                auto& tex = m_textures[id];
                tex.id = id;
                tex.target = target;
                tex.width = static_cast<uint32_t>(width);
                tex.height = static_cast<uint32_t>(height);
                tex.internal_format = kGLRGBA;
                tex.format = kGLRGBA;
                tex.type = 0x1401u;
                if (!tex.pixels.empty()) std::vector<uint8_t>().swap(tex.pixels);
            }
            gfx::upload_texture_async(id, std::move(job));
            static auto s_last_async_pump = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            if (now - s_last_async_pump >= std::chrono::milliseconds(40)) {
                s_last_async_pump = now;
                pump_loading_events();
            }
            return;
        }
    }
#endif

    static const bool s_tex_audit = (std::getenv("LCS_DIAG_AUDIT") != nullptr);
    const auto t0 = s_tex_audit ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    std::vector<uint8_t> rgba;
    if (!decode_compressed_to_rgba8(internal_format, static_cast<uint32_t>(width),
                                      static_cast<uint32_t>(height), image_size, data, rgba)) {
        static uint32_t s_last_unsupported = 0;
        if (s_last_unsupported != internal_format) {
            s_last_unsupported = internal_format;
            std::cerr << "[RenderBridge] Unsupported compressed texture fmt=0x"
                      << std::hex << internal_format << std::dec
                      << " (" << width << "x" << height << ", size=" << image_size << ")\n";
        }
        return;
    }
    if (upload_filter == UploadFilter::TyreBands) {
        smooth_tyre_bands(rgba, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        std::cout << "[RenderBridge] Tyre tread smoothed (" << width << "x" << height << ", texture "
                  << m_bound_textures[m_active_tex_unit] << ").\n";
    }
    if (upload_filter == UploadFilter::KeepCopy && m_bound_textures[m_active_tex_unit] != 0) {
        auto& src = m_hubcap_src[m_bound_textures[m_active_tex_unit]];
        src.width = static_cast<uint32_t>(width);
        src.height = static_cast<uint32_t>(height);
        src.rgba.assign(rgba.begin(), rgba.begin() + static_cast<size_t>(width) * height * 4u);
        src.generation = ++m_hubcap_generation;
    }
    const auto t1 = s_tex_audit ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

    static bool s_logged_first = false;
    if (!s_logged_first) {
        s_logged_first = true;
        std::cout << "[RenderBridge] Decoded compressed texture fmt=0x" << std::hex << internal_format
                  << std::dec << " (" << width << "x" << height << ") to RGBA8\n";
    }
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        const uint32_t id = m_bound_textures[m_active_tex_unit];
        if (id == 0) return;
        uint32_t mip_levels = 1;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto& tex = m_textures[id];
            if (wants_mip_chain(tex.min_filter)) mip_levels = 0;  // build below, outside the lock
            tex.id = id;
            tex.target = target;
            tex.width = static_cast<uint32_t>(width);
            tex.height = static_cast<uint32_t>(height);
            tex.internal_format = kGLRGBA;
            tex.format = kGLRGBA;
            tex.type = 0x1401u;
            if (!tex.pixels.empty()) std::vector<uint8_t>().swap(tex.pixels);
        }
        if (mip_levels == 0) {
            mip_levels = build_mip_chain(rgba, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        }
        const auto td0 = s_tex_audit ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        gfx::upload_texture_rgba8(id, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                          std::move(rgba), mip_levels);
        const auto td1 = s_tex_audit ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        uint64_t pump_ns = 0;
        static auto s_last_pump = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - s_last_pump >= std::chrono::milliseconds(40)) {
            s_last_pump = now;
            pump_loading_events();
            if (s_tex_audit) {
                pump_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - now).count());
            }
        }
        if (s_tex_audit) {
            const auto t_end = std::chrono::steady_clock::now();
            g_tmp_pvr_calls.fetch_add(1, std::memory_order_relaxed);
            g_tmp_pvr_px.fetch_add(static_cast<uint64_t>(width) * static_cast<uint64_t>(height), std::memory_order_relaxed);
            g_tmp_pvr_dec_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()), std::memory_order_relaxed);
            g_tmp_pvr_d3d_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(td1 - td0).count()), std::memory_order_relaxed);
            g_tmp_pvr_pump_ns.fetch_add(pump_ns, std::memory_order_relaxed);
            g_tmp_pvr_tot_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t_end - t0).count()), std::memory_order_relaxed);
        }
        return;
    }
#endif
    gl_tex_image_2d(target, level, kGLRGBA, width, height, border, kGLRGBA, 0x1401u, rgba.data());
}

void RenderBridge::gl_tex_parameteri(uint32_t target, uint32_t pname, int32_t param) {
    if (target != 0x0DE1) return; // GL_TEXTURE_2D
    uint32_t id = m_bound_textures[m_active_tex_unit];
    if (id == 0) return;
    auto& tex = m_textures[id];
    if (pname == 0x2802) { // GL_TEXTURE_WRAP_S
        tex.wrap_s = static_cast<uint32_t>(param);
    } else if (pname == 0x2803) { // GL_TEXTURE_WRAP_T
        tex.wrap_t = static_cast<uint32_t>(param);
    } else if (pname == 0x2800) { // GL_TEXTURE_MAG_FILTER
        tex.mag_filter = static_cast<uint32_t>(param);
    } else if (pname == 0x2801) { // GL_TEXTURE_MIN_FILTER
        tex.min_filter = static_cast<uint32_t>(param);
    }
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        const uint8_t axis = pname == 0x2802 ? kClampS : pname == 0x2803 ? kClampT : 0;
        const auto clamped = axis ? m_clamped_textures.find(id) : m_clamped_textures.end();
        gfx::set_texture_param(id, pname, clamped != m_clamped_textures.end() && (clamped->second & axis) ? 0x812F : param);
    }
#endif
}

void RenderBridge::gl_tex_parameterf(uint32_t target, uint32_t pname, float param) {
    gl_tex_parameteri(target, pname, static_cast<int32_t>(param));
}

void RenderBridge::gl_gen_framebuffers(int32_t n, uint32_t* framebuffers) {
    if (!framebuffers || n <= 0) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (int32_t i = 0; i < n; i++) {
        uint32_t id = m_next_fbo_id++;
        framebuffers[i] = id;
        GLFramebufferObject fbo;
        fbo.id = id;
        m_framebuffers[id] = fbo;
    }
}

void RenderBridge::gl_delete_framebuffers(int32_t n, const uint32_t* framebuffers) {
    if (!framebuffers || n <= 0) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (int32_t i = 0; i < n; i++) {
        if (m_bound_fbo == framebuffers[i]) {
            m_bound_fbo = 0;
        }
        m_framebuffers.erase(framebuffers[i]);
    }
}

void RenderBridge::gl_bind_framebuffer(uint32_t target, uint32_t fbo) {
    (void)target;
    m_bound_fbo = fbo;
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        if (fbo == 0) {
            gfx::bind_framebuffer(0, 0, 0, m_width, m_height);
            gl_viewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
            gl_scissor(m_scissor[0], m_scissor[1], m_scissor[2], m_scissor[3]);
        } else {
            auto& fbo_obj = m_framebuffers[fbo];
            fbo_obj.id = fbo;
            gfx::bind_framebuffer(
                fbo, fbo_obj.color_tex_id, fbo_obj.depth_tex_id, fbo_obj.width, fbo_obj.height);
        }
    }
#endif
}

void RenderBridge::gl_framebuffer_texture_2d(uint32_t target, uint32_t attachment,
                                             uint32_t textarget, uint32_t texture, int32_t level) {
    (void)target;
    (void)textarget;
    (void)level;
    if (m_bound_fbo == 0) return;
    uint32_t tex_w = 1024;
    uint32_t tex_h = 1024;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto tit = m_textures.find(texture);
        if (tit != m_textures.end() && tit->second.width > 0 && tit->second.height > 0) {
            tex_w = tit->second.width;
            tex_h = tit->second.height;
        }
        auto& fbo_obj = m_framebuffers[m_bound_fbo];
        fbo_obj.id = m_bound_fbo;
        if (texture != 0) {
            fbo_obj.width = tex_w;
            fbo_obj.height = tex_h;
        }
        if (attachment == 0x8D00 || attachment == 0x821A) { // GL_DEPTH_ATTACHMENT / GL_DEPTH_STENCIL_ATTACHMENT
            fbo_obj.depth_tex_id = texture;
        } else if (attachment == 0x8CE0) { // GL_COLOR_ATTACHMENT0
            fbo_obj.color_tex_id = texture;
        }
#if defined(LCS_HAS_GPU_BACKEND)
        if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
            gfx::bind_framebuffer(
                m_bound_fbo, fbo_obj.color_tex_id, fbo_obj.depth_tex_id, fbo_obj.width, fbo_obj.height);
        }
#endif
    }
}

void RenderBridge::gl_enable(uint32_t cap) {
    switch (cap) {
        case 0x0BE2: if (!m_blend_enabled) { m_blend_enabled = true; ++m_render_state_seq; } break;   // GL_BLEND
        case 0x0B71: if (!m_depth_test) { m_depth_test = true; ++m_render_state_seq; } break;         // GL_DEPTH_TEST
        case 0x0B90: if (!m_stencil_test) { m_stencil_test = true; ++m_render_state_seq; } break;     // GL_STENCIL_TEST
        case 0x0B44: if (!m_cull_enabled) { m_cull_enabled = true; ++m_render_state_seq; } break;     // GL_CULL_FACE
        case 0x0C11: if (!m_scissor_enabled) { m_scissor_enabled = true; ++m_render_state_seq; } break; // GL_SCISSOR_TEST
        case 0x8037: if (!m_polygon_offset_fill) { m_polygon_offset_fill = true; ++m_render_state_seq; } break; // GL_POLYGON_OFFSET_FILL
        default: break;
    }
}

void RenderBridge::gl_disable(uint32_t cap) {
    switch (cap) {
        case 0x0BE2: if (m_blend_enabled) { m_blend_enabled = false; ++m_render_state_seq; } break;
        case 0x0B71: if (m_depth_test) { m_depth_test = false; ++m_render_state_seq; } break;
        case 0x0B90: if (m_stencil_test) { m_stencil_test = false; ++m_render_state_seq; } break;
        case 0x0B44: if (m_cull_enabled) { m_cull_enabled = false; ++m_render_state_seq; } break;
        case 0x0C11: if (m_scissor_enabled) { m_scissor_enabled = false; ++m_render_state_seq; } break;
        case 0x8037: if (m_polygon_offset_fill) { m_polygon_offset_fill = false; ++m_render_state_seq; } break;
        default: break;
    }
}

void RenderBridge::gl_blend_func(uint32_t sfactor, uint32_t dfactor) {
    if (m_blend_src_rgb != sfactor || m_blend_dst_rgb != dfactor ||
        m_blend_src_alpha != sfactor || m_blend_dst_alpha != dfactor) {
        m_blend_src_rgb = sfactor;
        m_blend_dst_rgb = dfactor;
        m_blend_src_alpha = sfactor;
        m_blend_dst_alpha = dfactor;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_blend_func_separate(uint32_t src_rgb, uint32_t dst_rgb,
                                          uint32_t src_alpha, uint32_t dst_alpha) {
    if (m_blend_src_rgb != src_rgb || m_blend_dst_rgb != dst_rgb ||
        m_blend_src_alpha != src_alpha || m_blend_dst_alpha != dst_alpha) {
        m_blend_src_rgb = src_rgb;
        m_blend_dst_rgb = dst_rgb;
        m_blend_src_alpha = src_alpha;
        m_blend_dst_alpha = dst_alpha;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_blend_equation(uint32_t mode) {
    if (m_blend_eq_rgb != mode || m_blend_eq_alpha != mode) {
        m_blend_eq_rgb = mode;
        m_blend_eq_alpha = mode;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_blend_equation_separate(uint32_t mode_rgb, uint32_t mode_alpha) {
    if (m_blend_eq_rgb != mode_rgb || m_blend_eq_alpha != mode_alpha) {
        m_blend_eq_rgb = mode_rgb;
        m_blend_eq_alpha = mode_alpha;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_depth_func(uint32_t func) {
    if (m_depth_func != func) {
        m_depth_func = func;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_depth_mask(uint8_t flag) {
    const bool w = (flag != 0);
    if (m_depth_write != w) {
        m_depth_write = w;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_polygon_offset(float factor, float units) {
    const float nf = (factor == 0.0f) ? 0.0f : factor;
    const float nu = (units == 0.0f) ? 0.0f : units;
    if (m_polygon_offset_factor != nf || m_polygon_offset_units != nu) {
        m_polygon_offset_factor = nf;
        m_polygon_offset_units = nu;
        if (m_polygon_offset_fill) {
            ++m_render_state_seq;
        }
    }
}

void RenderBridge::gl_stencil_func(uint32_t func, int32_t ref, uint32_t mask) {
    const uint8_t r = static_cast<uint8_t>(std::clamp(ref, 0, 255));
    const uint8_t rm = static_cast<uint8_t>(mask & 0xFFu);
    if (m_stencil_func != func || m_stencil_ref != r || m_stencil_read_mask != rm) {
        m_stencil_func = func;
        m_stencil_ref = r;
        m_stencil_read_mask = rm;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_stencil_op(uint32_t sfail, uint32_t zfail, uint32_t zpass) {
    if (m_stencil_sfail != sfail || m_stencil_zfail != zfail || m_stencil_zpass != zpass) {
        m_stencil_sfail = sfail;
        m_stencil_zfail = zfail;
        m_stencil_zpass = zpass;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_stencil_mask(uint32_t mask) {
    const uint8_t wm = static_cast<uint8_t>(mask & 0xFFu);
    if (m_stencil_write_mask != wm) {
        m_stencil_write_mask = wm;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_cull_face(uint32_t mode) {
    if (m_cull_mode != mode) {
        m_cull_mode = mode;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_front_face(uint32_t mode) {
    if (m_front_face != mode) {
        m_front_face = mode;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_color_mask(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const uint8_t cm = static_cast<uint8_t>((r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0));
    if (m_color_mask != cm) {
        m_color_mask = cm;
        ++m_render_state_seq;
    }
}

void RenderBridge::gl_vertex_attrib4f(uint32_t index, float x, float y, float z, float w) {
    if (index >= 16) return;
    if (m_default_attribs[index][0] != x || m_default_attribs[index][1] != y ||
        m_default_attribs[index][2] != z || m_default_attribs[index][3] != w) {
        m_default_attribs[index][0] = x;
        m_default_attribs[index][1] = y;
        m_default_attribs[index][2] = z;
        m_default_attribs[index][3] = w;
        ++m_default_attr_seq;
    }
}

void RenderBridge::gl_uniform_iv(int32_t location, int32_t count, int32_t components, const int32_t* v) {
    if (location < 0 || count <= 0 || !v || m_bound_program == 0) return;
    int32_t base_loc = location % 1000;
    int32_t elem_offset = location / 1000;

    if (m_cached_prog_id != m_bound_program || !m_cached_prog) {
        auto it = m_programs.find(m_bound_program);
        if (it == m_programs.end()) return;
        m_cached_prog_id = m_bound_program;
        m_cached_prog = &it->second;
    }
    auto& prog = *m_cached_prog;
    if (base_loc < 0 || base_loc >= static_cast<int32_t>(prog.loc_to_member_vec.size())) return;
    int32_t midx = prog.loc_to_member_vec[base_loc];
    if (midx < 0) return;
    const auto& member = prog.uniform_layout[static_cast<size_t>(midx)];

    if (member.is_sampler) {
        if (components == 1) {
            for (int32_t i = 0; i < count; i++) {
                int32_t slot = member.sampler_slot + elem_offset + i;
                if (slot >= 0 && slot < 8) {
                    prog.sampler_units[slot] = static_cast<uint32_t>(std::max(0, v[i]));
                }
            }
        }
        return;
    }

    int32_t clamped_comp = std::clamp(components, 1, 4);
    for (int32_t i = 0; i < count; i++) {
        size_t off = member.byte_offset + static_cast<size_t>(elem_offset + i) * 16u;
        size_t bytes = static_cast<size_t>(clamped_comp) * sizeof(int32_t);
        if (off + bytes <= member.byte_offset + member.byte_size &&
            off + bytes <= prog.uniform_staging.size()) {
            std::memcpy(prog.uniform_staging.data() + off,
                        v + static_cast<size_t>(i) * static_cast<size_t>(components), bytes);
        }
    }
    prog.uniform_version++;
}

void RenderBridge::gl_uniform_fv(int32_t location, int32_t count, int32_t components, const float* v) {
    if (location < 0 || count <= 0 || !v || m_bound_program == 0) return;
    int32_t base_loc = location % 1000;
    int32_t elem_offset = location / 1000;

    if (m_cached_prog_id != m_bound_program || !m_cached_prog) {
        auto it = m_programs.find(m_bound_program);
        if (it == m_programs.end()) return;
        m_cached_prog_id = m_bound_program;
        m_cached_prog = &it->second;
    }
    auto& prog = *m_cached_prog;
    if (base_loc < 0 || base_loc >= static_cast<int32_t>(prog.loc_to_member_vec.size())) return;
    int32_t midx = prog.loc_to_member_vec[base_loc];
    if (midx < 0) return;
    const auto& member = prog.uniform_layout[static_cast<size_t>(midx)];
    if (member.is_sampler) return;

    int32_t clamped_comp = std::clamp(components, 1, 4);
    if (base_loc == prog.fog_params_loc && clamped_comp >= 2 && count == 1) {
        // Apply VCS-style atmospheric fog (fog.distance & fog.start) using unscaled TimeCycle farClip,
        // while preserving indoor FogStart >= 0 clamping for negative ExtraColour FogStart slots.
        float fixed_v[4] = {
            v[0],
            v[1],
            (clamped_comp > 2) ? v[2] : 0.0f,
            (clamped_comp > 3) ? v[3] : 0.0f
        };
        lcs::game::LcsDistance::instance().adjust_fog_parameters(fixed_v);
        size_t off = member.byte_offset + static_cast<size_t>(elem_offset) * 16u;
        size_t bytes = static_cast<size_t>(clamped_comp) * sizeof(float);
        if (off + bytes <= member.byte_offset + member.byte_size &&
            off + bytes <= prog.uniform_staging.size()) {
            std::memcpy(prog.uniform_staging.data() + off, fixed_v, bytes);
            prog.uniform_version++;
        }
        return;
    }
    for (int32_t i = 0; i < count; i++) {
        size_t off = member.byte_offset + static_cast<size_t>(elem_offset + i) * 16u;
        size_t bytes = static_cast<size_t>(clamped_comp) * sizeof(float);
        if (off + bytes <= member.byte_offset + member.byte_size &&
            off + bytes <= prog.uniform_staging.size()) {
            std::memcpy(prog.uniform_staging.data() + off,
                        v + static_cast<size_t>(i) * static_cast<size_t>(components), bytes);
        }
    }
    prog.uniform_version++;
}

void RenderBridge::gl_uniform_matrix_fv(int32_t location, int32_t count, int32_t dim,
                                        uint8_t transpose, const float* value) {
    if (location < 0 || count <= 0 || !value || m_bound_program == 0) return;
    if (dim != 2 && dim != 3 && dim != 4) return;
    int32_t base_loc = location % 1000;
    int32_t elem_offset = location / 1000;

    if (m_cached_prog_id != m_bound_program || !m_cached_prog) {
        auto it = m_programs.find(m_bound_program);
        if (it == m_programs.end()) return;
        m_cached_prog_id = m_bound_program;
        m_cached_prog = &it->second;
    }
    auto& prog = *m_cached_prog;
    if (base_loc < 0 || base_loc >= static_cast<int32_t>(prog.loc_to_member_vec.size())) return;
    int32_t midx = prog.loc_to_member_vec[base_loc];
    if (midx < 0) return;
    const auto& member = prog.uniform_layout[static_cast<size_t>(midx)];
    if (member.is_sampler) return;

    size_t mat_stride_bytes = static_cast<size_t>(dim) * 16u;
    for (int32_t i = 0; i < count; i++) {
        size_t mat_off = member.byte_offset + static_cast<size_t>(elem_offset + i) * mat_stride_bytes;
        if (mat_off + mat_stride_bytes > member.byte_offset + member.byte_size ||
            mat_off + mat_stride_bytes > prog.uniform_staging.size()) {
            break;
        }
        const float* src = value + static_cast<size_t>(i) * static_cast<size_t>(dim * dim);
        for (int32_t r = 0; r < dim; r++) {
            float* dst_row = reinterpret_cast<float*>(
                prog.uniform_staging.data() + mat_off + static_cast<size_t>(r) * 16u);
            if (transpose == 0) {
                std::memcpy(dst_row, src + static_cast<size_t>(r * dim),
                            static_cast<size_t>(dim) * sizeof(float));
            } else {
                for (int32_t c = 0; c < dim; c++) {
                    dst_row[c] = src[c * dim + r];
                }
            }
        }
    }
    prog.uniform_version++;
}

void RenderBridge::gl_vertex_attrib_pointer(uint32_t index, int32_t size, uint32_t type,
                                            uint8_t normalized, int32_t stride, uint64_t pointer) {
    if (index >= 16) return;
    auto& vao = m_vaos[m_bound_vao];
    auto& a = vao.attribs[index];
    const bool norm = (normalized != 0);
    if (a.size == size && a.type == type && a.normalized == norm &&
        a.stride == stride && a.pointer == pointer && a.vbo_id == m_bound_array_buffer) {
        return;
    }
    a.size = size;
    a.type = type;
    a.normalized = norm;
    a.stride = stride;
    a.pointer = pointer;
    a.vbo_id = m_bound_array_buffer;
    vao.cached_valid = false;
    vao.gen = m_next_vao_gen++;
}

void RenderBridge::gl_enable_vertex_attrib_array(uint32_t index) {
    if (index < 16) {
        auto& vao = m_vaos[m_bound_vao];
        const uint16_t bit = static_cast<uint16_t>(1u << index);
        if (vao.attribs[index].enabled && (vao.enabled_mask & bit)) return;
        vao.attribs[index].enabled = true;
        vao.enabled_mask |= bit;
        vao.cached_valid = false;
        vao.gen = m_next_vao_gen++;
    }
}

void RenderBridge::gl_disable_vertex_attrib_array(uint32_t index) {
    if (index < 16) {
        auto& vao = m_vaos[m_bound_vao];
        const uint16_t bit = static_cast<uint16_t>(1u << index);
        if (!vao.attribs[index].enabled && !(vao.enabled_mask & bit)) return;
        vao.attribs[index].enabled = false;
        vao.enabled_mask &= static_cast<uint16_t>(~bit);
        vao.cached_valid = false;
        vao.gen = m_next_vao_gen++;
    }
}

void RenderBridge::gl_gen_vertex_arrays(int32_t n, uint32_t* arrays) {
    if (!arrays || n <= 0) return;
    if (m_vaos.empty()) {
        m_vaos.resize(1);
        m_vaos[0].valid = true;
    }
    for (int32_t i = 0; i < n; ++i) {
        uint32_t id = 0;
        if (!m_free_vaos.empty()) {
            id = m_free_vaos.back();
            m_free_vaos.pop_back();
            m_vaos[id] = GLVaoObject{};
        } else {
            id = static_cast<uint32_t>(m_vaos.size());
            m_vaos.emplace_back();
        }
        m_vaos[id].valid = true;
        m_vaos[id].gen = m_next_vao_gen++;
        arrays[i] = id;
    }
}

void RenderBridge::gl_delete_vertex_arrays(int32_t n, const uint32_t* arrays) {
    if (!arrays || n <= 0) return;
    for (int32_t i = 0; i < n; ++i) {
        const uint32_t id = arrays[i];
        if (id > 0 && id < m_vaos.size() && m_vaos[id].valid) {
            if (m_bound_vao == id) {
                gl_bind_vertex_array(0);
            }
            m_vaos[id] = GLVaoObject{};
            m_free_vaos.push_back(id);
        }
    }
}

void RenderBridge::gl_bind_vertex_array(uint32_t array) {
    const uint32_t target = (array < m_vaos.size() && m_vaos[array].valid) ? array : 0;
    if (m_bound_vao == target) return;
    m_bound_vao = target;
    m_active_attribs = &m_vaos[target].attribs;
    m_bound_element_buffer = m_vaos[target].element_buffer;
}

void RenderBridge::dispatch_d3d12_draw(uint32_t mode, int32_t first_vertex, int32_t count,
                                        bool indexed, uint32_t index_type, const void* indices,
                                        uint32_t uniform_copy_bytes) {
#if defined(LCS_HAS_GPU_BACKEND)
    if (count <= 0 || m_bound_program == 0 ||
        m_backend != gfx::active_backend() || !gfx::is_initialized()) {
        return;
    }

    if (m_cached_prog_id != m_bound_program || !m_cached_prog) {
        auto pit = m_programs.find(m_bound_program);
        if (pit == m_programs.end()) return;
        m_cached_prog_id = m_bound_program;
        m_cached_prog = &pit->second;
    }
    const auto& prog = *m_cached_prog;

    static const RenderBridge* s_state_owner = nullptr;
    static uint64_t s_cached_state_seq = 0;
    static gfx::RenderState s_cached_state{};
    if (s_state_owner != this || s_cached_state_seq != m_render_state_seq) {
        s_cached_state.blend_enabled = m_blend_enabled;
        s_cached_state.blend_src_rgb = m_blend_src_rgb;
        s_cached_state.blend_dst_rgb = m_blend_dst_rgb;
        s_cached_state.blend_src_alpha = m_blend_src_alpha;
        s_cached_state.blend_dst_alpha = m_blend_dst_alpha;
        s_cached_state.blend_eq_rgb = m_blend_eq_rgb;
        s_cached_state.blend_eq_alpha = m_blend_eq_alpha;
        s_cached_state.depth_test = m_depth_test;
        s_cached_state.depth_write = m_depth_write;
        s_cached_state.depth_func = m_depth_func;
        s_cached_state.polygon_offset_fill = m_polygon_offset_fill;
        s_cached_state.polygon_offset_factor = m_polygon_offset_factor;
        s_cached_state.polygon_offset_units = m_polygon_offset_units;
        s_cached_state.stencil_enable = m_stencil_test;
        s_cached_state.stencil_func = m_stencil_func;
        s_cached_state.stencil_ref = m_stencil_ref;
        s_cached_state.stencil_read_mask = m_stencil_read_mask;
        s_cached_state.stencil_write_mask = m_stencil_write_mask;
        s_cached_state.stencil_sfail = m_stencil_sfail;
        s_cached_state.stencil_zfail = m_stencil_zfail;
        s_cached_state.stencil_zpass = m_stencil_zpass;
        s_cached_state.cull_enabled = m_cull_enabled;
        s_cached_state.cull_mode = m_cull_mode;
        s_cached_state.front_face = m_front_face;
        s_cached_state.scissor_enabled = m_scissor_enabled;
        s_cached_state.color_mask = m_color_mask;
        s_state_owner = this;
        s_cached_state_seq = m_render_state_seq;
    }
    const gfx::RenderState& state = s_cached_state;

    GLVaoObject& vao = m_vaos[m_bound_vao];
    const auto& attribs = vao.attribs;
    const uint32_t active_mask = static_cast<uint32_t>(vao.enabled_mask);
    auto* fast_attrs = vao.cached_fast_attrs.data();

    if (vao.cached_valid &&
        vao.cached_buf_table_epoch == m_buffer_table_epoch &&
        vao.cached_default_attr_seq == m_default_attr_seq) {
        for (uint8_t k = 0; k < vao.cached_active_count; ++k) {
            const uint8_t idx = vao.cached_active_locs[k];
            const GLBufferObject* bp = vao.cached_attr_bps[idx];
            if (bp && fast_attrs[idx].vbo_version != bp->version) {
                if (attribs[idx].pointer < bp->data.size()) {
                    fast_attrs[idx].vbo_version = bp->version;
                    fast_attrs[idx].vbo_mutations = bp->mutations;
                    fast_attrs[idx].vbo_data = bp->data.data();
                    fast_attrs[idx].vbo_size = bp->data.size();
                } else {
                    vao.cached_valid = false;
                    vao.cached_all_attribs_vbo = false;
                    break;
                }
            }
        }
    } else {
        vao.cached_valid = false;
    }

    if (!vao.cached_valid) {
        bool all_vbo_ok = true;
        uint32_t last_vbo_id = 0;
        GLBufferObject* last_bp = nullptr;
        vao.cached_active_count = 0;
        for (uint32_t i = 0; i < 16; i++) {
            fast_attrs[i].enabled = 0;
            fast_attrs[i].vbo_id = 0;
            fast_attrs[i].vbo_data = nullptr;
            vao.cached_attr_bps[i] = nullptr;
            if (i < 8 && (active_mask & (1u << i)) == 0) {
                fast_attrs[i].size = 4;
                fast_attrs[i].type = 0x1406;
                fast_attrs[i].stride = 0;
                fast_attrs[i].normalized = 0;
                std::memcpy(fast_attrs[i].default_val, m_default_attribs[i], sizeof(fast_attrs[i].default_val));
            }
        }
        for (uint32_t m_active = active_mask, i = 0; m_active; m_active >>= 1, ++i) {
            if ((m_active & 1u) == 0) continue;
            vao.cached_active_locs[vao.cached_active_count++] = static_cast<uint8_t>(i);
            auto& fa = fast_attrs[i];
            const auto& src_a = attribs[i];
            fa.size = static_cast<uint32_t>(src_a.size);
            fa.type = src_a.type;
            fa.normalized = src_a.normalized ? 1u : 0u;
            fa.stride = static_cast<uint32_t>(std::max(0, src_a.stride));
            fa.enabled = 1u;
            std::memcpy(fa.default_val, m_default_attribs[i], sizeof(fa.default_val));
            if (src_a.vbo_id != 0) {
                GLBufferObject* bp = (src_a.vbo_id == last_vbo_id) ? last_bp : lookup_buffer_fast(src_a.vbo_id);
                last_vbo_id = src_a.vbo_id;
                last_bp = bp;
                vao.cached_attr_bps[i] = bp;
                if (bp && src_a.pointer < bp->data.size()) {
                    fa.vbo_id = src_a.vbo_id;
                    fa.vbo_version = bp->version;
                    fa.vbo_mutations = bp->mutations;
                    fa.vbo_data = bp->data.data();
                    fa.vbo_size = bp->data.size();
                    fa.pointer_offset = src_a.pointer;
                } else {
                    fa.vbo_id = 0;
                    all_vbo_ok = false;
                }
            } else {
                fa.vbo_id = 0;
                all_vbo_ok = false;
            }
        }
        vao.cached_ebo_bp = (vao.element_buffer != 0) ? lookup_buffer_fast(vao.element_buffer) : nullptr;
        vao.cached_all_attribs_vbo = all_vbo_ok;
        vao.cached_buf_table_epoch = m_buffer_table_epoch;
        vao.cached_default_attr_seq = m_default_attr_seq;
        vao.cached_valid = all_vbo_ok && (vao.element_buffer == 0 || vao.cached_ebo_bp != nullptr);
    }

    const bool all_attribs_vbo = (mode != 6) && vao.cached_all_attribs_vbo;
    GLBufferObject* ebo_bp = (indexed && m_bound_element_buffer != 0) ? vao.cached_ebo_bp : nullptr;
    const uint64_t ebo_offset = reinterpret_cast<uint64_t>(indices);
    if (indexed && m_bound_element_buffer != 0 && (!ebo_bp || ebo_offset >= ebo_bp->data.size())) {
        return;
    }
    const bool fast_ebo_ok = !indexed || (ebo_bp != nullptr);

    uint32_t bound_tex[8]{};
    for (uint32_t s = 0; s < 8; s++) {
        uint32_t unit = prog.sampler_units[s];
        bound_tex[s] = (unit < 16) ? m_bound_textures[unit] : 0;
    }

    const uint8_t* u_ptr = prog.uniform_staging.empty() ? nullptr : prog.uniform_staging.data();
    const uint32_t full_u_size = static_cast<uint32_t>(prog.uniform_staging.size());
    const uint32_t u_size = (uniform_copy_bytes > 0u && uniform_copy_bytes < full_u_size)
        ? uniform_copy_bytes : full_u_size;

    if (all_attribs_vbo && fast_ebo_ok) {
        gfx::FastEboRef ebo_ref{};
        if (indexed) {
            ebo_ref.ebo_id = m_bound_element_buffer;
            ebo_ref.ebo_version = ebo_bp->version;
            ebo_ref.ebo_mutations = ebo_bp->mutations;
            ebo_ref.ebo_data = ebo_bp->data.data();
            ebo_ref.ebo_size = ebo_bp->data.size();
            ebo_ref.index_byte_offset = ebo_offset;
        }
        const gfx::FastVaoLayout vao_hint{
            m_bound_vao,
            vao.gen,
            m_default_attr_seq,
            m_render_state_seq
        };
        gfx::draw_fast(
            m_bound_program, state, mode,
            static_cast<uint32_t>(std::max(0, first_vertex)),
            static_cast<uint32_t>(count),
            indexed, index_type, ebo_ref,
            u_ptr, full_u_size, prog.uniform_version,
            bound_tex, active_mask, fast_attrs, &vao_hint, u_size);
    } else {
        gfx::VertexAttrDraw attrs[16]{};
        for (uint32_t i = 0; i < 16; i++) {
            attrs[i].size = attribs[i].size;
            attrs[i].type = attribs[i].type;
            attrs[i].normalized = attribs[i].normalized;
            attrs[i].stride = attribs[i].stride;
            for (int c = 0; c < 4; c++) attrs[i].default_val[c] = m_default_attribs[i][c];
            if (!attribs[i].enabled) continue;
            if (fast_attrs[i].vbo_data != nullptr) {
                attrs[i].base_ptr = fast_attrs[i].vbo_data + fast_attrs[i].pointer_offset;
                attrs[i].available_bytes = fast_attrs[i].vbo_size - static_cast<size_t>(fast_attrs[i].pointer_offset);
            } else if (attribs[i].vbo_id == 0 && attribs[i].pointer != 0) {
                attrs[i].base_ptr = reinterpret_cast<const void*>(attribs[i].pointer);
                attrs[i].available_bytes = 16u * 1024u * 1024u;
            }
        }

        const void* idx_ptr = nullptr;
        size_t idx_bytes = 0;
        uint32_t max_vertex_index = 0;

        if (indexed) {
            size_t elem_sz = (index_type == 0x1405) ? 4 : ((index_type == 0x1401) ? 1 : 2);
            const uint8_t* raw = nullptr;
            uint32_t index_count = static_cast<uint32_t>(count);
            if (ebo_bp) {
                idx_ptr = ebo_bp->data.data() + ebo_offset;
                idx_bytes = ebo_bp->data.size() - static_cast<size_t>(ebo_offset);
                uint32_t avail_count = static_cast<uint32_t>(idx_bytes / elem_sz);
                index_count = std::min<uint32_t>(index_count, avail_count);
                raw = static_cast<const uint8_t*>(idx_ptr);
            } else {
                idx_bytes = static_cast<size_t>(count) * elem_sz;
                m_idx_staging.resize(idx_bytes);
                if (!lcs::cpu::DynarmicCore::read_guest_memory(
                        reinterpret_cast<uint64_t>(indices), m_idx_staging.data(), idx_bytes)) {
                    return;
                }
                idx_ptr = m_idx_staging.data();
                raw = m_idx_staging.data();
            }
            auto read_idx = [&](uint32_t i) -> uint32_t {
                if (index_type == 0x1405) {
                    uint32_t v = 0; std::memcpy(&v, raw + i * 4, 4); return v;
                }
                if (index_type == 0x1401) return raw[i];
                uint16_t v = 0; std::memcpy(&v, raw + i * 2, 2); return v;
            };
            for (uint32_t i = 0; i < index_count; i++) {
                uint32_t idx = read_idx(i);
                if (idx > max_vertex_index) max_vertex_index = idx;
            }
        } else {
            max_vertex_index = static_cast<uint32_t>(first_vertex) + static_cast<uint32_t>(count) - 1;
        }

        uint32_t vert_count = indexed ? (max_vertex_index + 1) : static_cast<uint32_t>(count);
        for (uint32_t i = 0; i < 16; i++) {
            if (!attribs[i].enabled || attribs[i].vbo_id != 0 || attribs[i].pointer == 0) continue;
            uint32_t comps = std::min<uint32_t>(attribs[i].size, 4);
            size_t comp_bytes = 4;
            switch (attribs[i].type) {
                case 0x1400: case 0x1401: comp_bytes = 1; break;
                case 0x1402: case 0x1403: comp_bytes = 2; break;
            }
            size_t eff_stride = (attribs[i].stride > 0) ? static_cast<size_t>(attribs[i].stride) : (comp_bytes * comps);
            size_t total_bytes = static_cast<size_t>(vert_count) * eff_stride;
            m_vert_staging[i].resize(total_bytes);
            uint64_t src_ptr = indexed ? attribs[i].pointer : (attribs[i].pointer + static_cast<uint64_t>(first_vertex) * eff_stride);
            if (!lcs::cpu::DynarmicCore::read_guest_memory(src_ptr, m_vert_staging[i].data(), total_bytes)) {
                return;
            }
            attrs[i].base_ptr = m_vert_staging[i].data();
            attrs[i].available_bytes = total_bytes;
        }

        gfx::draw(
            m_bound_program, state, mode,
            static_cast<uint32_t>(std::max(0, first_vertex)),
            static_cast<uint32_t>(count),
            indexed, index_type, idx_ptr, idx_bytes,
            u_ptr, u_size,
            bound_tex, active_mask, attrs);
    }
#else
    (void)mode; (void)first_vertex; (void)count; (void)indexed; (void)index_type; (void)indices;
#endif
}

void RenderBridge::gl_draw_arrays(uint32_t mode, int32_t first, int32_t count) {
    m_draw_calls++;
    if (m_draw_records.size() < 200) {
        std::lock_guard<std::mutex> lock(m_mutex);
        GLDrawRecord rec;
        rec.frame = m_frame_count;
        rec.program = m_bound_program;
        rec.mode = mode;
        rec.count = count;
        rec.indexed = false;
        rec.tex0 = m_bound_textures[0];
        rec.fbo = m_bound_fbo;
        auto& attribs = get_program_attribs(m_bound_program);
        for (uint32_t i = 0; i < 8; i++) {
            rec.attribs[i] = attribs[i];
            if (attribs[i].enabled) rec.active_mask |= (1u << i);
        }
        m_draw_records.push_back(rec);
    }
    dispatch_d3d12_draw(mode, first, count, false, 0, nullptr);
}

// A skinned mesh of the lit view: is its root bone in the shot, 1.5-10 m from the camera? The
// matrices are the program's staged uniforms as GL gave them (column-major).
void RenderBridge::note_character_draw() {
    if (m_bound_program == 0) return;
    if (m_cached_prog_id != m_bound_program || !m_cached_prog) {
        auto it = m_programs.find(m_bound_program);
        if (it == m_programs.end()) return;
        m_cached_prog_id = m_bound_program;
        m_cached_prog = &it->second;
    }
    const auto& p = *m_cached_prog;
    if (p.skin_bones_off < 0) return;
    const size_t need = static_cast<size_t>(std::max({p.world_off, p.view_off, p.proj_off, p.skin_bones_off})) + 64;
    if (p.uniform_staging.size() < need) return;
    auto mat = [&](int32_t off) { return reinterpret_cast<const float*>(p.uniform_staging.data() + off); };
    auto mul = [](const float* m, const float v[4], float out[4]) {
        for (int r = 0; r < 4; ++r) out[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
    };
    const float* bone = mat(p.skin_bones_off);
    const float root[4] = {bone[12], bone[13], bone[14], 1.0f};
    float world[4], view[4], clip[4];
    mul(mat(p.world_off), root, world);
    mul(mat(p.view_off), world, view);
    mul(mat(p.proj_off), view, clip);
    const float dist = std::sqrt(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
    if (clip[3] <= 0.05f || dist < 1.5f || dist > 10.0f) return;  // not a close-up of a hand, not a passer-by
    const float nx = clip[0] / clip[3], ny = clip[1] / clip[3];
    if (std::fabs(nx) < 0.8f && ny > -1.25f && ny < 0.8f) ++m_chars_in_view;
}

// Half a face is painted and mirrored down the middle, right at the edge of the texture. With the wrap mode the game asks
// for, smoothing takes in the opposite edge there and draws a line down the face and the chest (Giovanni Casa). A mesh that
// stays inside its texture has no use for wrapping: it stops at the edge.
void RenderBridge::clamp_character_edges(int32_t count, uint32_t index_type, const void* indices) {
    const uint32_t tex = m_bound_textures[0];
    if (!m_cached_prog || m_cached_prog_id != m_bound_program || m_cached_prog->skin_bones_off < 0 || tex == 0 || index_type != 0x1403 || count <= 0) return;
    auto& prog = *m_cached_prog;
    const auto uv = prog.attrib_locations.find("in_texcoord");
    if (uv == prog.attrib_locations.end() || uv->second < 0 || uv->second >= 16) return;
    const auto& at = get_program_attribs(m_bound_program)[uv->second];
    const GLBufferObject* vbo = at.enabled && at.vbo_id ? lookup_buffer_fast(at.vbo_id) : nullptr;
    const GLBufferObject* ebo = lookup_buffer_fast(m_bound_element_buffer);
    if (!vbo || !ebo || at.stride <= 0 || at.type != 0x1401 || at.normalized) return;  // bytes, over 255 in the shader
    const uint64_t first = reinterpret_cast<uint64_t>(indices);
    const uint64_t key = (static_cast<uint64_t>(at.vbo_id) * 0x9E3779B1ull) ^ (static_cast<uint64_t>(m_bound_element_buffer) << 21) ^ first ^
                         (static_cast<uint64_t>(count) << 44);
    CharacterUv& mesh = m_character_uv[key];
    if (mesh.vbo_version != vbo->version || mesh.ebo_version != ebo->version) {
        mesh = {vbo->version, ebo->version, {255, 255}};
        if (first + static_cast<size_t>(count) * 2u > ebo->data.size()) return;
        mesh.high[0] = mesh.high[1] = 0;
        for (int32_t i = 0; i < count; ++i) {
            uint16_t v = 0;
            std::memcpy(&v, ebo->data.data() + first + static_cast<size_t>(i) * 2u, 2);
            const size_t from = static_cast<size_t>(at.pointer) + v * static_cast<size_t>(at.stride);
            if (from + 2 > vbo->data.size()) continue;
            for (size_t axis = 0; axis < 2; ++axis) mesh.high[axis] = std::max(mesh.high[axis], vbo->data[from + axis]);
        }
    }
    float scale[4] = {1, 1, 0, 0};
    if (const auto ul = prog.uniform_locations.find("vc_ins_vec4_texture_params"); ul != prog.uniform_locations.end()) {
        uint32_t off = 0, size = 0;
        if (get_uniform_layout_offset(m_bound_program, ul->second, off, size) && off + 16 <= prog.uniform_staging.size())
            std::memcpy(scale, prog.uniform_staging.data() + off, sizeof(scale));
    }
    uint8_t axes = 0;
    for (size_t axis = 0; axis < 2; ++axis) {
        // Texcoords come in steps of 1/255: the seam of a face mapped to 0..0.5 sits at 128, a little past the edge.
        if ((mesh.high[axis] - 2.5f) / 255.0f * scale[axis] <= 1.0f) axes |= axis ? kClampT : kClampS;
    }
    set_texture_clamped(tex, axes);
}

// A weapon shop's display: the sun, wherever it is, leaves the side of the weapon facing the fixed
// camera in shade (Portland's pistol and Micro SMG came out black). Like a spotlight behind the
// camera, the lit draws within 3 m of it take a strong key light along the view, a little from
// above, and a brighter ambient. Restored after the draw (restore_display_light).
bool RenderBridge::apply_display_light(DisplayLight& saved) {
    if (!m_display_light || m_bound_program == 0) return false;
    auto it = m_programs.find(m_bound_program);
    if (it == m_programs.end()) return false;
    auto& p = it->second;
    if (p.light0_dir_off < 0 || p.light0_col_off < 0 || p.ambient_off < 0 || p.world_off < 0 || p.view_off < 0) return false;
    const size_t need = static_cast<size_t>(std::max({p.light0_dir_off, p.light0_col_off, p.ambient_off, p.world_off, p.view_off})) + 64;
    if (p.uniform_staging.size() < need) return false;
    auto* base = p.uniform_staging.data();
    const auto* world = reinterpret_cast<const float*>(base + p.world_off);
    const auto* view = reinterpret_cast<const float*>(base + p.view_off);
    // the camera's position and forward axis from the (rigid, column-major) view matrix
    const float cx = -(view[0] * view[12] + view[1] * view[13] + view[2] * view[14]);
    const float cy = -(view[4] * view[12] + view[5] * view[13] + view[6] * view[14]);
    const float cz = -(view[8] * view[12] + view[9] * view[13] + view[10] * view[14]);
    const float dx = world[12] - cx, dy = world[13] - cy, dz = world[14] - cz;
    if (dx * dx + dy * dy + dz * dz > 9.0f) return false;
    float fx = -view[2], fy = -view[6], fz = -view[10] - 0.35f;
    const float len = std::sqrt(fx * fx + fy * fy + fz * fz);
    if (len < 1e-4f) return false;
    auto* dir = reinterpret_cast<float*>(base + p.light0_dir_off);
    auto* col = reinterpret_cast<float*>(base + p.light0_col_off);
    auto* amb = reinterpret_cast<float*>(base + p.ambient_off);
    saved.prog = &p;
    std::memcpy(saved.dir, dir, sizeof(saved.dir));
    std::memcpy(saved.col, col, sizeof(saved.col));
    std::memcpy(saved.amb, amb, sizeof(saved.amb));
    dir[0] = fx / len;
    dir[1] = fy / len;
    dir[2] = fz / len;
    for (int c = 0; c < 3; ++c) {
        col[c] = std::max(col[c], 1.8f);  // a spotlight on dark gunmetal
        amb[c] = std::max(amb[c], 0.8f);
    }
    p.uniform_version++;
    return true;
}

void RenderBridge::restore_display_light(const DisplayLight& saved) {
    if (!saved.prog) return;
    auto* base = saved.prog->uniform_staging.data();
    std::memcpy(base + saved.prog->light0_dir_off, saved.dir, sizeof(saved.dir));
    std::memcpy(base + saved.prog->light0_col_off, saved.col, sizeof(saved.col));
    std::memcpy(base + saved.prog->ambient_off, saved.amb, sizeof(saved.amb));
    saved.prog->uniform_version++;
}

// LCS_DIAG_NEARDRAWS=1: every 200th frame, the lit draws within 3 m of the camera with their lights
// and per-object vectors ([NearDraw]) - what lights a shop's weapon.
void RenderBridge::diag_near_draw() {
    static const bool s_on = std::getenv("LCS_DIAG_NEARDRAWS") != nullptr;
    if (!s_on || m_frame_count % 200 != 199 || m_bound_program == 0) return;
    auto it = m_programs.find(m_bound_program);
    if (it == m_programs.end()) return;
    const auto& p = it->second;
    const float* world = nullptr;
    const float* view = nullptr;
    auto get = [&](const char* name) -> const float* {
        for (const auto& m : p.uniform_layout) {
            if (!m.is_sampler && m.name == name && m.byte_offset + 16 <= p.uniform_staging.size()) {
                return reinterpret_cast<const float*>(p.uniform_staging.data() + m.byte_offset);
            }
        }
        return nullptr;
    };
    world = get("vc_ins_mat4_transform");
    view = get("vc_scn_mat4_view");
    if (!world || !view) return;
    // camera position from the view matrix (column-major, rigid): -R^T t
    const float cx = -(view[0] * view[12] + view[1] * view[13] + view[2] * view[14]);
    const float cy = -(view[4] * view[12] + view[5] * view[13] + view[6] * view[14]);
    const float cz = -(view[8] * view[12] + view[9] * view[13] + view[10] * view[14]);
    const float dx = world[12] - cx, dy = world[13] - cy, dz = world[14] - cz;
    if (dx * dx + dy * dy + dz * dz > 64.0f) return;
    auto v4 = [&](const char* name) {
        std::string out;
        if (const float* v = get(name)) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), " %s=(%.2f,%.2f,%.2f,%.2f)", name + 7, v[0], v[1], v[2], v[3]);
            out = buf;
        }
        return out;
    };
    std::cout << "  [NearDraw] f=" << m_frame_count << " prog=" << m_bound_program << " tex=" << m_bound_textures[0]
              << " fbo=" << m_bound_fbo << " pos=" << world[12] << "," << world[13] << "," << world[14]
              << v4("vc_scn_vec4_ambient_colour") << v4("vc_scn_vec4_light0_col") << v4("vc_scn_vec4_light0_dir")
              << v4("vc_ins_vec4_custom1") << v4("vc_ins_vec4_custom2") << v4("fc_ins_vec4_custom4")
              << v4("vc_scn_vec4_emissive_colour") << std::endl;
}

void RenderBridge::gl_draw_elements(uint32_t mode, int32_t count, uint32_t type, const void* indices) {
    m_draw_calls++;
    note_character_draw();
    clamp_character_edges(count, type, indices);
    diag_near_draw();
    if (m_draw_records.size() < 200) {
        std::lock_guard<std::mutex> lock(m_mutex);
        GLDrawRecord rec;
        rec.frame = m_frame_count;
        rec.program = m_bound_program;
        rec.mode = mode;
        rec.count = count;
        rec.index_type = type;
        rec.indexed = true;
        rec.ebo_id = m_bound_element_buffer;
        rec.tex0 = m_bound_textures[0];
        rec.fbo = m_bound_fbo;
        auto& attribs = get_program_attribs(m_bound_program);
        for (uint32_t i = 0; i < 8; i++) {
            rec.attribs[i] = attribs[i];
            if (attribs[i].enabled) rec.active_mask |= (1u << i);
        }
        m_draw_records.push_back(rec);
    }
    uint32_t hubcap_tex = 0;  // the hubcap's smoothed copy, bound for this draw only
    if (m_bound_textures[0] < m_tyre_textures.size() && m_tyre_textures[m_bound_textures[0]]) {
        static const bool s_diag_tyre = std::getenv("LCS_DIAG_TYRE_MESH") != nullptr;
        if (s_diag_tyre) diag_tyre_mesh(count, type, indices);
        if (m_tyre_textures[m_bound_textures[0]] == 2) hubcap_tex = hubcap_texture_for_draw(count, type, indices);
        round_wheel_mesh(count, type, indices);  // may switch to the rounded copy of the mesh
    }
    const uint32_t saved_tex0 = m_bound_textures[0];
    if (hubcap_tex) m_bound_textures[0] = hubcap_tex;
    DisplayLight light;
    const bool relit = apply_display_light(light);
    draw_dented(count, type, indices, [&] { dispatch_d3d12_draw(mode, 0, count, true, type, indices); });
    if (relit) restore_display_light(light);
    m_bound_textures[0] = saved_tex0;
}

RenderBridge::BatchProgramView RenderBridge::get_batch_program_view(uint32_t program_id) {
    BatchProgramView view{};
    if (program_id == 0) return view;
    if (m_cached_prog_id != program_id || !m_cached_prog) {
        auto it = m_programs.find(program_id);
        if (it == m_programs.end()) return view;
        m_cached_prog_id = program_id;
        m_cached_prog = &it->second;
    }
    auto& prog = *m_cached_prog;
    view.staging_data    = prog.uniform_staging.empty() ? nullptr : prog.uniform_staging.data();
    view.staging_size    = static_cast<uint32_t>(prog.uniform_staging.size());
    view.compact_bytes   = prog.uniform_compact_bytes ? prog.uniform_compact_bytes : view.staging_size;
    view.uniform_version = &prog.uniform_version;
    view.fog_params_loc  = prog.fog_params_loc;
    return view;
}

bool RenderBridge::get_uniform_layout_offset(uint32_t program_id, int32_t location,
                                             uint32_t& out_offset, uint32_t& out_size) {
    if (program_id == 0 || location < 0) return false;
    if (m_cached_prog_id != program_id || !m_cached_prog) {
        auto it = m_programs.find(program_id);
        if (it == m_programs.end()) return false;
        m_cached_prog_id = program_id;
        m_cached_prog = &it->second;
    }
    const auto& prog = *m_cached_prog;
    const int32_t base_loc = location % 1000;
    const int32_t elem_off = location / 1000;
    if (base_loc < 0 || base_loc >= static_cast<int32_t>(prog.loc_to_member_vec.size())) return false;
    const int32_t midx = prog.loc_to_member_vec[base_loc];
    if (midx < 0) return false;
    const auto& m = prog.uniform_layout[static_cast<size_t>(midx)];
    if (m.is_sampler) return false;
    const uint64_t byte_off = static_cast<uint64_t>(m.byte_offset) + static_cast<uint64_t>(elem_off) * 16ULL;
    if (byte_off >= m.byte_offset + m.byte_size || byte_off >= prog.uniform_staging.size()) return false;
    out_offset = static_cast<uint32_t>(byte_off);
    out_size   = static_cast<uint32_t>((m.byte_offset + m.byte_size) - byte_off);
    return true;
}

void RenderBridge::draw_elements_batched_compact(uint32_t mode, int32_t count, uint32_t type,
                                                 const void* indices, uint32_t uniform_copy_bytes) {
    m_draw_calls++;
    note_character_draw();
    clamp_character_edges(count, type, indices);
    diag_near_draw();
    uint32_t hubcap_tex = 0;  // the hubcap's smoothed copy, bound for this draw only
    if (m_bound_textures[0] < m_tyre_textures.size() && m_tyre_textures[m_bound_textures[0]]) {
        static const bool s_diag_tyre = std::getenv("LCS_DIAG_TYRE_MESH") != nullptr;
        if (s_diag_tyre) diag_tyre_mesh(count, type, indices);
        if (m_tyre_textures[m_bound_textures[0]] == 2) hubcap_tex = hubcap_texture_for_draw(count, type, indices);
        round_wheel_mesh(count, type, indices);  // may switch to the rounded copy of the mesh
    }
    const uint32_t saved_tex0 = m_bound_textures[0];
    if (hubcap_tex) m_bound_textures[0] = hubcap_tex;
    DisplayLight light;
    const bool relit = apply_display_light(light);
    draw_dented(count, type, indices, [&] { dispatch_d3d12_draw(mode, 0, count, true, type, indices, uniform_copy_bytes); });
    if (relit) restore_display_light(light);
    m_bound_textures[0] = saved_tex0;
}

void RenderBridge::gl_get_integerv(uint32_t pname, int32_t* params) {
    if (!params) return;
    switch (pname) {
        case 0x0BA2: // GL_VIEWPORT
            params[0] = m_viewport[0];
            params[1] = m_viewport[1];
            params[2] = m_viewport[2];
            params[3] = m_viewport[3];
            break;
        case 0x0C10: // GL_SCISSOR_BOX
            params[0] = m_scissor[0];
            params[1] = m_scissor[1];
            params[2] = m_scissor[2];
            params[3] = m_scissor[3];
            break;
        case 0x0D33: *params = 4096; break;  // GL_MAX_TEXTURE_SIZE
        case 0x851C: *params = 4096; break;  // GL_MAX_CUBE_MAP_TEXTURE_SIZE
        case 0x84E8: *params = 4096; break;  // GL_MAX_RENDERBUFFER_SIZE
        case 0x8869: *params = 16; break;    // GL_MAX_VERTEX_ATTRIBS
        case 0x8DFB: *params = 256; break;   // GL_MAX_VERTEX_UNIFORM_VECTORS
        case 0x8DFD: *params = 256; break;   // GL_MAX_FRAGMENT_UNIFORM_VECTORS
        case 0x8DFC: *params = 16; break;    // GL_MAX_VARYING_VECTORS
        case 0x8872: *params = 16; break;    // GL_MAX_TEXTURE_IMAGE_UNITS
        case 0x8B4C: *params = 16; break;    // GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS
        case 0x8B4D: *params = 32; break;    // GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS
        case 0x0D52: *params = 8; break;     // GL_RED_BITS
        case 0x0D53: *params = 8; break;     // GL_GREEN_BITS
        case 0x0D54: *params = 8; break;     // GL_BLUE_BITS
        case 0x0D55: *params = 8; break;     // GL_ALPHA_BITS
        case 0x0D56: *params = 24; break;    // GL_DEPTH_BITS
        case 0x0D57: *params = 8; break;     // GL_STENCIL_BITS
        case 0x8CA6: *params = static_cast<int32_t>(m_bound_fbo); break; // GL_FRAMEBUFFER_BINDING
        case 0x8009: *params = 0x8006; break; // GL_BLEND_EQUATION (GL_FUNC_ADD)
        case 0x883D: *params = 0x8006; break; // GL_BLEND_EQUATION_ALPHA
        default:     *params = 0; break;
    }
}

void RenderBridge::gl_get_floatv(uint32_t pname, float* params) {
    if (!params) return;
    switch (pname) {
        case 0x846E: // GL_ALIASED_LINE_WIDTH_RANGE
            params[0] = 1.0f;
            params[1] = 8.0f;
            break;
        case 0x846D: // GL_ALIASED_POINT_SIZE_RANGE
            params[0] = 1.0f;
            params[1] = 64.0f;
            break;
        case 0x84FF: // GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
            *params = 16.0f;
            break;
        default:
            *params = 0.0f;
            break;
    }
}

void RenderBridge::gl_get_booleanv(uint32_t pname, uint8_t* params) {
    (void)pname;
    if (params) *params = 0;
}

void RenderBridge::dump_diagnostics(const std::string& filepath) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::ofstream ofs(filepath);
    if (!ofs) return;

    ofs << "=== GTA: LCS RenderBridge Diagnostics ===\n";
    ofs << "Frames: " << m_frame_count << " | Draws: " << m_draw_calls
        << " | Shaders: " << m_shaders.size() << " | Programs: " << m_programs.size()
        << " | Textures: " << m_textures.size() << " | Buffers: " << m_buffers.size() << "\n";
    ofs << "Last ClearColor: (" << m_clear_color[0] << ", " << m_clear_color[1]
        << ", " << m_clear_color[2] << ", " << m_clear_color[3] << ")\n\n";

    std::map<uint32_t, GLProgramObject> sorted_progs(m_programs.begin(), m_programs.end());
    for (const auto& [pid, prog] : sorted_progs) {
        ofs << "--- Program " << pid << " (VS=" << prog.vertex_shader
            << ", FS=" << prog.fragment_shader << ") ---\n";
        ofs << "Attribs:";
        for (const auto& [aname, aloc] : prog.attrib_locations) {
            ofs << " " << aname << "=" << aloc;
        }
        ofs << "\nUniforms:";
        for (const auto& [uname, uloc] : prog.uniform_locations) {
            ofs << " " << uname << "=" << uloc;
        }
        ofs << "\n";
        auto vs_it = m_shaders.find(prog.vertex_shader);
        if (vs_it != m_shaders.end()) {
            ofs << "[VS " << prog.vertex_shader << " (preprocessed)]:\n" << vs_it->second.preprocessed << "\n";
        }
        auto fs_it = m_shaders.find(prog.fragment_shader);
        if (fs_it != m_shaders.end()) {
            ofs << "[FS " << prog.fragment_shader << " (preprocessed)]:\n" << fs_it->second.preprocessed << "\n";
        }
        if (vs_it != m_shaders.end() && fs_it != m_shaders.end()) {
            auto hlsl = translate_program_to_hlsl(vs_it->second.preprocessed, fs_it->second.preprocessed, prog.attrib_locations);
            ofs << "[Program " << pid << " VS HLSL]:\n" << hlsl.vs_hlsl << "\n";
            ofs << "[Program " << pid << " PS HLSL]:\n" << hlsl.ps_hlsl << "\n";
        }
    }

    ofs << "\n=== Textures Summary (first 30 & >= 488) ===\n";
    std::map<uint32_t, GLTextureObject> sorted_tex(m_textures.begin(), m_textures.end());
    int tcount = 0;
    for (const auto& [tid, tex] : sorted_tex) {
        if (tcount < 30 || tid >= 488) {
            ofs << "Tex " << tid << ": " << tex.width << "x" << tex.height
                << " int=0x" << std::hex << tex.internal_format
                << " fmt=0x" << tex.format << " type=0x" << tex.type
                << " bytes=" << std::dec << tex.pixels.size() << "\n";
        }
        tcount++;
    }

    ofs << "\n=== Buffers Summary (first 30) ===\n";
    std::map<uint32_t, GLBufferObject> sorted_buf(m_buffers.begin(), m_buffers.end());
    int bcount = 0;
    for (const auto& [bid, buf] : sorted_buf) {
        if (bcount++ >= 30) break;
        ofs << "Buf " << bid << ": target=0x" << std::hex << buf.target
            << " bytes=" << std::dec << buf.data.size() << "\n";
    }

    ofs << "\n=== Draw Records (count=" << m_draw_records.size() << ") ===\n";
    for (size_t i = 0; i < m_draw_records.size(); i++) {
        const auto& r = m_draw_records[i];
        ofs << "Draw #" << i << " frame=" << r.frame
            << " prog=" << r.program
            << (r.indexed ? " Elements" : " Arrays")
            << " mode=" << r.mode
            << " count=" << r.count
            << " idxType=0x" << std::hex << r.index_type << std::dec
            << " ebo=" << r.ebo_id
            << " tex0=" << r.tex0
            << " fbo=" << r.fbo
            << " mask=0x" << std::hex << r.active_mask << std::dec << "\n";
        for (uint32_t a = 0; a < 8; a++) {
            if (r.active_mask & (1u << a)) {
                const auto& attr = r.attribs[a];
                ofs << "    attr[" << a << "] size=" << attr.size
                    << " type=0x" << std::hex << attr.type << std::dec
                    << " norm=" << (attr.normalized ? 1 : 0)
                    << " stride=" << attr.stride
                    << " vbo=" << attr.vbo_id
                    << " ptr=0x" << std::hex << attr.pointer << std::dec << "\n";
            }
        }
    }
}

void RenderBridge::set_loading_bar(bool active, float progress) {
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::set_loading_bar(active, progress);
    }
#else
    (void)active;
    (void)progress;
#endif
}

void RenderBridge::present_loading_bar(float progress) {
#if defined(LCS_HAS_GPU_BACKEND)
    if (m_backend == gfx::active_backend() && gfx::is_initialized()) {
        gfx::present_loading_bar(progress);
    }
#else
    (void)progress;
#endif
}

void init_render_bridge() {
    RenderBridge::instance().initialize(RenderBackend::Direct3D12);
}

void dispatch_frame() {
    RenderBridge::instance().egl_swap_buffers(0, 0);
}

} // namespace lcs::graphics
