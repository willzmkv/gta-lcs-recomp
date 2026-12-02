#include "ui/imgui_overlay.h"

#include "game/lcs_prompts.h"
#include "game/lcs_save_thumbs.h"
#include "game/lcs_subtitles.h"
#include "game/lcs_trainer.h"
#include "graphics/render_bridge.h"
#include "graphics/window.h"
#include "input/input_system.h"
#include "input/pc_controls.h"
#include "settings/settings.h"
#include "ui/diag_overlay.h"
#include "ui/global_menu.h"
#include "ui/ui_assets.h"
#include "ui/ui_theme.h"

#include "imgui.h"
#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx12.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
#endif

#define STB_IMAGE_IMPLEMENTATION
#include "stb/stb_image.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace lcs::ui_overlay {

namespace {
bool g_initialized = false;
bool g_prev_blocking = false;
bool g_assets_loaded = false;
#if defined(LCS_PLATFORM_WINDOWS)
constexpr uint32_t kSrvHeapCapacity = 320;
ID3D12Device* g_device = nullptr;
ID3D12CommandQueue* g_queue = nullptr;
Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> g_imgui_srv_heap;
UINT g_imgui_srv_stride = 0;
std::array<uint64_t, kSrvHeapCapacity / 64> g_imgui_srv_used_mask{};

struct UploadedTexture {
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    ui::assets::RealTexture tex;
};

UploadedTexture g_map_tex;
UploadedTexture g_char_tex[4];
UploadedTexture g_ctrl_tex[5];
UploadedTexture g_logo_tex;
UploadedTexture g_mm_bg_tex;
UploadedTexture g_mm_toni_tex;
UploadedTexture g_mm_logo_tex;
UploadedTexture g_radar_sprites[64]; // Indexed directly by 1-based CRadar::pRadarSprites ID
UploadedTexture g_skyline_tex;
UploadedTexture g_loading_tex[4];
UploadedTexture g_menu_icons[static_cast<int>(ui::assets::MenuIcon::Count)];
struct LoadedArt {
    bool tried = false;
    UploadedTexture up;
    ui::assets::CharacterArt art;
};
LoadedArt g_char_art[static_cast<int>(ui::assets::Character::Count)];
struct LoadedThumb {
    UploadedTexture up;
    std::filesystem::file_time_type stamp{};
    bool present = false;
};
LoadedThumb g_thumbs[9];
// Textures replaced while frames that drew them may still be in flight: freed a few frames later.
struct RetiredTexture {
    UploadedTexture up;
    int frames = 0;
};
std::vector<RetiredTexture> g_retired;
std::unordered_map<std::string, UploadedTexture> g_prompt_textures;

bool alloc_srv_slot(D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) {
    uint32_t slot = kSrvHeapCapacity;
    for (uint32_t i = 0; i < kSrvHeapCapacity; ++i) {
        const uint32_t w = i >> 6;
        const uint64_t bit = 1ULL << (i & 63u);
        if ((g_imgui_srv_used_mask[w] & bit) == 0) {
            g_imgui_srv_used_mask[w] |= bit;
            slot = i;
            break;
        }
    }
    if (slot >= kSrvHeapCapacity) return false;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = g_imgui_srv_heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = g_imgui_srv_heap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += static_cast<SIZE_T>(slot) * g_imgui_srv_stride;
    gpu.ptr += static_cast<SIZE_T>(slot) * g_imgui_srv_stride;
    *out_cpu = cpu;
    *out_gpu = gpu;
    return true;
}

void imgui_srv_alloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) {
    alloc_srv_slot(out_cpu, out_gpu);
}

void imgui_srv_free(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE);

void free_uploaded_texture(UploadedTexture& t) {
    if (t.tex.id && g_imgui_srv_heap && g_imgui_srv_stride) {
        const UINT64 gpu_base = g_imgui_srv_heap->GetGPUDescriptorHandleForHeapStart().ptr;
        const UINT64 slot = (static_cast<UINT64>(t.tex.id) - gpu_base) / g_imgui_srv_stride;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = g_imgui_srv_heap->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(slot) * g_imgui_srv_stride;
        imgui_srv_free(nullptr, cpu, D3D12_GPU_DESCRIPTOR_HANDLE{});
    }
    t = UploadedTexture{};
}

void age_retired_textures() {
    for (auto& r : g_retired) {
        if (++r.frames > 4) free_uploaded_texture(r.up);
    }
    g_retired.erase(std::remove_if(g_retired.begin(), g_retired.end(), [](const RetiredTexture& r) { return r.frames > 4; }),
                    g_retired.end());
}

void imgui_srv_free(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    if (!g_imgui_srv_heap || g_imgui_srv_stride == 0) return;
    const SIZE_T base = g_imgui_srv_heap->GetCPUDescriptorHandleForHeapStart().ptr;
    if (cpu.ptr >= base) {
        const uint32_t slot = static_cast<uint32_t>((cpu.ptr - base) / g_imgui_srv_stride);
        if (slot < kSrvHeapCapacity) g_imgui_srv_used_mask[slot >> 6] &= ~(1ULL << (slot & 63u));
    }
}

bool upload_rgba_to_d3d12(const uint8_t* rgba, int w, int h, UploadedTexture& out) {
    if (!g_device || !g_queue || !rgba || w <= 0 || h <= 0) return false;

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC tex_desc{};
    tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex_desc.Width = static_cast<UINT64>(w);
    tex_desc.Height = static_cast<UINT>(h);
    tex_desc.DepthOrArraySize = 1;
    tex_desc.MipLevels = 1;
    tex_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    Microsoft::WRL::ComPtr<ID3D12Resource> tex_res;
    if (FAILED(g_device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &tex_desc,
                                                 D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&tex_res)))) {
        return false;
    }

    const UINT row_pitch = (static_cast<UINT>(w) * 4u + 255u) & ~255u;
    const UINT64 upload_size = static_cast<UINT64>(row_pitch) * static_cast<UINT64>(h);

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buf_desc{};
    buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Width = upload_size;
    buf_desc.Height = 1;
    buf_desc.DepthOrArraySize = 1;
    buf_desc.MipLevels = 1;
    buf_desc.SampleDesc.Count = 1;
    buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    Microsoft::WRL::ComPtr<ID3D12Resource> upload_buf;
    if (FAILED(g_device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buf_desc,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload_buf)))) {
        return false;
    }

    uint8_t* mapped = nullptr;
    D3D12_RANGE read_range{0, 0};
    if (FAILED(upload_buf->Map(0, &read_range, reinterpret_cast<void**>(&mapped)))) return false;
    for (int y = 0; y < h; ++y) {
        std::memcpy(mapped + static_cast<size_t>(y) * row_pitch,
                    rgba + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u,
                    static_cast<size_t>(w) * 4u);
    }
    upload_buf->Unmap(0, nullptr);

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> alloc;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cl;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    if (FAILED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)))) return false;
    if (FAILED(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&cl)))) return false;
    if (FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;

    D3D12_TEXTURE_COPY_LOCATION dst_loc{};
    dst_loc.pResource = tex_res.Get();
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_loc.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource = upload_buf.Get();
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src_loc.PlacedFootprint.Offset = 0;
    src_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    src_loc.PlacedFootprint.Footprint.Width = static_cast<UINT>(w);
    src_loc.PlacedFootprint.Footprint.Height = static_cast<UINT>(h);
    src_loc.PlacedFootprint.Footprint.Depth = 1;
    src_loc.PlacedFootprint.Footprint.RowPitch = row_pitch;

    cl->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = tex_res.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cl->ResourceBarrier(1, &barrier);
    cl->Close();

    ID3D12CommandList* lists[] = {cl.Get()};
    g_queue->ExecuteCommandLists(1, lists);
    g_queue->Signal(fence.Get(), 1);
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (ev) {
        fence->SetEventOnCompletion(1, ev);
        WaitForSingleObject(ev, INFINITE);
        CloseHandle(ev);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    if (!alloc_srv_slot(&cpu, &gpu)) return false;

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    g_device->CreateShaderResourceView(tex_res.Get(), &srv, cpu);

    out.resource = tex_res;
    out.tex.id = static_cast<ImTextureID>(gpu.ptr);
    out.tex.w = w;
    out.tex.h = h;
    return true;
}

bool load_png_file(const std::string& path, UploadedTexture& out) {
    if (!std::filesystem::exists(path)) return false;
    int w = 0, h = 0, ch = 0;
    stbi_uc* px = stbi_load(path.c_str(), &w, &h, &ch, 4);
    if (!px) return false;
    const bool ok = upload_rgba_to_d3d12(px, w, h, out);
    stbi_image_free(px);
    return ok;
}

// The pause menu's art, from the user's iPad files (assets/ipad/Textures_Shared/menu), reworked as it
// loads: the sub-menu background's skyline (buildings RGB 23 on a sky of 30) becomes a white alpha
// mask, the menu glyphs become white keeping their alpha. Nothing is written back.
// A cut-out artwork, first use only. The edges the figure touches (more than 3% of their length
// opaque) are the ones it is cut along.
const ui::assets::CharacterArt& load_character_art(ui::assets::Character who) {
    LoadedArt& la = g_char_art[static_cast<int>(who)];
    if (la.tried) return la.art;
    la.tried = true;
    static constexpr const char* kNames[] = {"toni", "maria", "vincenzo", "toshiko", "mcray", "casa", "mickey", "bouncer", "hopper"};
    static constexpr int kFallback[] = {1, 2, 0, 3, 0, 1, 2, 3, 0};  // menu_sub_N - 1
    const int i = static_cast<int>(who);
    // Toni: the main menu's own art (mainmenu/toni_main.png, clean edges) before the cut-out one.
    std::string path = std::string("launcher/assets/characters/art_") + kNames[i] + ".png";
    if (who == ui::assets::Character::Toni && std::filesystem::exists("launcher/assets/mainmenu/toni_main.png")) {
        path = "launcher/assets/mainmenu/toni_main.png";
    }
    int w = 0, h = 0, ch = 0;
    stbi_uc* px = std::filesystem::exists(path) ? stbi_load(path.c_str(), &w, &h, &ch, 4) : nullptr;
    if (px) {
        // Trim to the figure (the main menu art sits in a 2000x1125 canvas).
        int x0 = w, y0 = h, x1 = -1, y1 = -1;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (px[(static_cast<size_t>(y) * w + x) * 4 + 3] > 12) {
                    x0 = std::min(x0, x); x1 = std::max(x1, x);
                    y0 = std::min(y0, y); y1 = std::max(y1, y);
                }
            }
        }
        if (x1 >= x0 && (x0 > 0 || y0 > 0 || x1 < w - 1 || y1 < h - 1)) {
            const int cw = x1 - x0 + 1, chh = y1 - y0 + 1;
            for (int y = 0; y < chh; ++y) {
                std::memmove(px + static_cast<size_t>(y) * cw * 4, px + (static_cast<size_t>(y + y0) * w + x0) * 4,
                             static_cast<size_t>(cw) * 4);
            }
            w = cw;
            h = chh;
        }
        auto edge = [&](bool column, int index) {
            const int n = column ? h : w;
            int opaque = 0;
            for (int k = 0; k < n; ++k) {
                const int x = column ? index : k, y = column ? k : index;
                opaque += px[(static_cast<size_t>(y) * w + x) * 4 + 3] > 128;
            }
            return opaque * 33 > n;
        };
        la.art.cutLeft = edge(true, 0);
        la.art.cutRight = edge(true, w - 1);
        la.art.cutBottom = edge(false, h - 1);
        if (upload_rgba_to_d3d12(px, w, h, la.up)) la.art.tex = la.up.tex;
        stbi_image_free(px);
    }
    if (!la.art.tex.valid()) {
        la.art.tex = g_char_tex[kFallback[i]].tex;  // the iPad portraits are cut on the left and at the bottom
        la.art.cutLeft = true;
        la.art.cutRight = false;
        la.art.cutBottom = true;
    }
    return la.art;
}

const ui::assets::RealTexture& load_save_thumb(int slot) {
    static const ui::assets::RealTexture kNone{};
    if (slot < 0 || slot >= 9) return kNone;
    LoadedThumb& t = g_thumbs[slot];
    const std::string path = lcs::game::save_thumbs::path_for_slot(slot);
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (ec) {
        if (t.present) g_retired.push_back({std::move(t.up), 0});
        t = LoadedThumb{};
        return kNone;
    }
    if (t.present && stamp == t.stamp) return t.up.tex;
    if (t.present) g_retired.push_back({std::move(t.up), 0});
    t = LoadedThumb{};
    t.stamp = stamp;
    t.present = true;
    int w = 0, h = 0, ch = 0;
    if (stbi_uc* px = stbi_load(path.c_str(), &w, &h, &ch, 4)) {
        upload_rgba_to_d3d12(px, w, h, t.up);
        stbi_image_free(px);
    }
    return t.up.tex;
}

void load_menu_art() {
    const std::string dir = "assets/ipad/Textures_Shared/menu/";
    auto load_rgba = [](const std::string& path, int& w, int& h) -> stbi_uc* {
        if (!std::filesystem::exists(path)) return nullptr;
        int ch = 0;
        return stbi_load(path.c_str(), &w, &h, &ch, 4);
    };
    int w = 0, h = 0;
    if (stbi_uc* px = load_rgba(dir + "Sub_menu_background.png", w, h)) {
        for (int i = 0; i < w * h; ++i) {
            const int lum = (px[i * 4] + px[i * 4 + 1] + px[i * 4 + 2]) / 3;
            px[i * 4 + 3] = static_cast<stbi_uc>(std::clamp((30 - lum) * 255 / 7, 0, 255));
            px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = 255;
        }
        upload_rgba_to_d3d12(px, w, h, g_skyline_tex);
        stbi_image_free(px);
    }
    for (int i = 0; i < 4; ++i) load_png_file(dir + "Loading_Screen_" + std::to_string(i + 1) + ".png", g_loading_tex[i]);
    static constexpr const char* kIcons[] = {"menu_Save", "menu_Load", "menu_Settings", "menu_Stats", "menu_Brief",
                                             "menu_Quit", "menu_Cheats", "menu_Display2", "menu_StartGame"};
    static_assert(sizeof(kIcons) / sizeof(kIcons[0]) == static_cast<size_t>(ui::assets::MenuIcon::Count));
    for (size_t k = 0; k < sizeof(kIcons) / sizeof(kIcons[0]); ++k) {
        if (stbi_uc* px = load_rgba(dir + kIcons[k] + ".png", w, h)) {
            for (int i = 0; i < w * h; ++i) px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = 255;
            upload_rgba_to_d3d12(px, w, h, g_menu_icons[k]);
            stbi_image_free(px);
        }
    }
}

// Load the user's 2000x2000 HD Liberty City map (fallback to 64 RADAR00..63 tiles if missing)
bool load_real_liberty_city_map(UploadedTexture& out) {
    const std::string hd_path = "launcher/assets/liberty_city_hd_map.png";
    if (std::filesystem::exists(hd_path)) {
        if (load_png_file(hd_path, out)) {
            std::cout << "[GlobalMenu] Loaded HD Liberty City map (" << out.tex.w << "x" << out.tex.h << ")\n";
            return true;
        }
    }
    constexpr int kGrid = 8;
    constexpr int kTileOut = 128;
    constexpr int kAtlas = kGrid * kTileOut;
    std::vector<uint8_t> atlas(static_cast<size_t>(kAtlas) * kAtlas * 4u, 0);
    int loaded = 0;

    for (int idx = 0; idx < 64; ++idx) {
        char path[256];
        std::snprintf(path, sizeof(path), "assets/ipad/Textures_Shared/RADAR%02d/radar%02d.png", idx, idx);
        int w = 0, h = 0, ch = 0;
        stbi_uc* px = stbi_load(path, &w, &h, &ch, 4);
        if (!px) continue;
        const int gx = idx % kGrid;
        const int gy = idx / kGrid;
        for (int dy = 0; dy < kTileOut; ++dy) {
            const int sy = (dy * h) / kTileOut;
            for (int dx = 0; dx < kTileOut; ++dx) {
                const int sx = (dx * w) / kTileOut;
                const size_t src_i = (static_cast<size_t>(sy) * w + sx) * 4u;
                const size_t dst_i = (static_cast<size_t>(gy * kTileOut + dy) * kAtlas + (gx * kTileOut + dx)) * 4u;
                const uint8_t r = px[src_i + 0];
                const uint8_t g = px[src_i + 1];
                const uint8_t b = px[src_i + 2];
                const uint8_t a = px[src_i + 3];
                const bool is_ocean_bg = (a < 20) || (r >= 242 && g >= 242 && b >= 242);
                atlas[dst_i + 0] = r;
                atlas[dst_i + 1] = g;
                atlas[dst_i + 2] = b;
                atlas[dst_i + 3] = is_ocean_bg ? 0 : a;
            }
        }
        stbi_image_free(px);
        loaded++;
    }
    if (loaded == 0) return false;
    return upload_rgba_to_d3d12(atlas.data(), kAtlas, kAtlas, out);
}

void load_all_real_assets() {
    load_real_liberty_city_map(g_map_tex);

    static constexpr const char* kCharsHd[4] = {
        "launcher/assets/characters/menu_sub_1.png",
        "launcher/assets/characters/menu_sub_2.png",
        "launcher/assets/characters/menu_sub_3.png",
        "launcher/assets/characters/menu_sub_4.png",
    };
    static constexpr const char* kChars[4] = {
        "assets/ipad/Textures_Shared/menu/menu_sub_1.png",
        "assets/ipad/Textures_Shared/menu/menu_sub_2.png",
        "assets/ipad/Textures_Shared/menu/menu_sub_3.png",
        "assets/ipad/Textures_Shared/menu/menu_sub_4.png",
    };
    int chars_ok = 0;
    for (int i = 0; i < 4; ++i) {
        if (load_png_file(kCharsHd[i], g_char_tex[i]) || load_png_file(kChars[i], g_char_tex[i])) chars_ok++;
    }

    static constexpr const char* kCtrls[5] = {
        "launcher/assets/controllers/xbox.png",
        "launcher/assets/controllers/ps5.png",
        "launcher/assets/controllers/ps2.png",
        "launcher/assets/controllers/switch.png",
        "launcher/assets/controllers/kb_mouse.png",
    };
    int ctrls_ok = 0;
    for (int i = 0; i < 5; ++i) {
        if (load_png_file(kCtrls[i], g_ctrl_tex[i])) ctrls_ok++;
    }

    if (!load_png_file("launcher/assets/characters/menu_LCSLogo.png", g_logo_tex)) {
        load_png_file("assets/ipad/Textures_Shared/menu/menu_LCSLogo.png", g_logo_tex);
    }
    load_png_file("launcher/assets/mainmenu/lcs_panels_bg.jpg", g_mm_bg_tex);
    load_menu_art();
    load_png_file("launcher/assets/mainmenu/toni_main.png", g_mm_toni_tex);
    load_png_file("launcher/assets/mainmenu/lcs_logo.png", g_mm_logo_tex);

    // Exact 1-based CRadar::pRadarSprites mapping verified against libGame.so (0x811da0 / LoadTextures 0x357924)
    struct SpriteFile { int id; const char* path; };
    static constexpr SpriteFile kSpriteFiles[] = {
        { 1, "assets/ipad/Textures_Shared/touch_fe/radar_player_centre.png"}, // CentreSprite
        { 3, "assets/ipad/Textures_Shared/touch_fe/radar_north.png"},         // NorthSprite
        {10, "assets/ipad/Textures_Shared/touch_fe/radar_phil.png"},          // PhilSprite
        {16, "assets/ipad/Textures_Shared/touch_fe/radar_gun.png"},           // GunSprite (Ammu-Nation)
        {19, "assets/ipad/Textures_Shared/touch_fe/radar_save.png"},          // SaveHouseSprite
        {20, "assets/ipad/Textures_Shared/hud/radar_strip.png"},              // StripSprite
        {25, "assets/ipad/Textures_Shared/hud/property.png"},                 // PropertySprite
        {27, "assets/ipad/Textures_Shared/touch_fe/radar_spray.png"},         // SpraySprite (Pay 'n' Spray)
        {28, "assets/ipad/Textures_Shared/hud/tshirt.png"},                   // TShirtSprite
        {30, "assets/ipad/Textures_Shared/hud/phone.png"},                    // PhoneSprite
        {31, "assets/ipad/Textures_Shared/touch_fe/radar_8Ball.png"},         // EightBallSprite
        {32, "assets/ipad/Textures_Shared/hud/radar_Burner.png"},             // BurnerSprite
        {33, "assets/ipad/Textures_Shared/touch_fe/radar_Cipriani.png"},      // CiprianiSprite
        {34, "assets/ipad/Textures_Shared/touch_fe/radar_Donald.png"},        // DonaldSprite
        {35, "assets/ipad/Textures_Shared/touch_fe/radar_Joseph.png"},        // JosephSprite (JD)
        {36, "assets/ipad/Textures_Shared/touch_fe/radar_Leone.png"},         // LeoneSprite
        {37, "assets/ipad/Textures_Shared/touch_fe/radar_Maria.png"},         // MariaSprite
        {38, "assets/ipad/Textures_Shared/touch_fe/radar_McRay.png"},         // McraySprite
        {39, "assets/ipad/Textures_Shared/touch_fe/radar_Toshiko.png"},       // ToshikoSprite
        {40, "assets/ipad/Textures_Shared/touch_fe/radar_Vincenzo.png"},      // VincenzoSprite
        {41, "assets/ipad/Textures_Shared/hud/radar_Bomb.png"},               // BombSprite
        {42, "assets/ipad/Textures_Shared/hud/radar_cShop.png"},              // ClothesShopSprite
        {43, "assets/ipad/Textures_Shared/hud/radar_propertyR.png"},          // PropertyRedSprite
        {44, "assets/ipad/Textures_Shared/touch_fe/radar_flag.png"},          // PhilCassidySprite -> radar_flag.png
        {45, "assets/ipad/Textures_Shared/hud/radar_powerup.png"},            // PowerupSprite
        {47, "assets/ipad/Textures_Shared/touch_fe/radar_mp_checkpoint.png"}, // MPCheckPoint
        {54, "assets/ipad/Textures_Shared/touch_fe/radar_arrow.png"},         // MapHereSprite0
        {62, "assets/ipad/Textures_Shared/touch_fe/radar_player_target.png"}, // MapWayPoint
    };
    int icons_ok = 0;
    for (const auto& sf : kSpriteFiles) {
        if (sf.id >= 0 && sf.id < 64 && load_png_file(sf.path, g_radar_sprites[sf.id])) icons_ok++;
    }

    // Load real Kenney Input Prompts PNGs from launcher/assets/prompts/{kb_mouse,xbox,ps,switch}/
    int prompts_ok = 0;
    static constexpr const char* kPromptDirs[] = {
        "launcher/assets/prompts/kb_mouse",
        "launcher/assets/prompts/xbox",
        "launcher/assets/prompts/ps",
        "launcher/assets/prompts/switch",
    };
    std::error_code ec;
    for (const char* dir : kPromptDirs) {
        if (!std::filesystem::exists(dir, ec)) continue;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string fname = entry.path().filename().string();
            UploadedTexture ut;
            if (load_png_file(entry.path().generic_string(), ut)) {
                g_prompt_textures.emplace(fname, std::move(ut));
                prompts_ok++;
            }
        }
    }
    static constexpr const char* kTutSprites[][2] = {
        {"RADARBOMB",     "assets/ipad/Textures_Shared/touch_fe/hud_tut_radarBomb.png"},
        {"RADARCLOTHES",  "assets/ipad/Textures_Shared/touch_fe/hud_tut_radarClothes.png"},
        {"RADARFLAG",     "assets/ipad/Textures_Shared/touch_fe/hud_tut_radarFlag.png"},
        {"RADARGUN",      "assets/ipad/Textures_Shared/touch_fe/hud_tut_radarGun.png"},
        {"RADARSPRAY",    "assets/ipad/Textures_Shared/touch_fe/hud_tut_radarSpray.png"},
        {"*HUD_TUT_TICK", "assets/ipad/Textures_Shared/touch_fe/hud_tut_tick.png"},
        {"HUD_TUT_TICK",  "assets/ipad/Textures_Shared/touch_fe/hud_tut_tick.png"},
        {"ZOOMIN",        "assets/ipad/Textures_Shared/touch_fe/hud_tut_zoomin.png"},
        {"ZOOMOUT",       "assets/ipad/Textures_Shared/touch_fe/hud_tut_zoomout.png"},
    };
    for (const auto& ts : kTutSprites) {
        UploadedTexture ut;
        if (load_png_file(ts[1], ut)) {
            g_prompt_textures.emplace(ts[0], std::move(ut));
            prompts_ok++;
        }
    }
    std::cout << "[GlobalMenu] Real assets loaded (chars=" << chars_ok << "/4, controllers=" << ctrls_ok
              << "/5, radar_sprites=" << icons_ok << "/" << (sizeof(kSpriteFiles) / sizeof(kSpriteFiles[0]))
              << ", prompts=" << prompts_ok
              << ", logo=" << (g_logo_tex.tex.valid() ? "ok" : "n/a") << ")\n";
}
#endif

void draw_fps_counter() {
    const int mode = lcs::settings::get().display_fps_counter;
    if (mode <= 0) return;

    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float s = std::clamp(io.DisplaySize.y / 900.0f, 0.85f, 2.0f);
    char buf[64];
    if (mode == 1) {
        std::snprintf(buf, sizeof(buf), "%.0f FPS", io.Framerate);
    } else {
        const float ms = (io.Framerate > 0.1f) ? (1000.0f / io.Framerate) : 0.0f;
        std::snprintf(buf, sizeof(buf), "%.0f FPS  (%.2f ms)", io.Framerate, ms);
    }
    ImGui::PushFont(ui::fontSemibold(), 16.0f * s);
    const ImVec2 ts = ImGui::CalcTextSize(buf);
    const float padX = 10.0f * s;
    const float padY = 5.0f * s;
    const float margin = 12.0f * s;
    const float boxW = ts.x + padX * 2.0f;
    // Place top-right when GlobalMenu is open (clear of centered tabs) and top-center in gameplay (clear of HUD & radar)
    const float posX = ui::globalMenuOpen() ? (io.DisplaySize.x - boxW - 20.0f * s) : (io.DisplaySize.x - boxW) * 0.5f;
    const float posY = ui::globalMenuOpen() ? 14.0f * s : margin;
    const ImVec2 p0(posX, posY);
    const ImVec2 p1(p0.x + boxW, posY + ts.y + padY * 2.0f);
    dl->AddRectFilled(p0, p1, ui::palette::u32(ui::palette::kHeaderBg, 0.85f), 4.0f * s);
    dl->AddRectFilled(p0, ImVec2(p0.x + 3.0f * s, p1.y), ui::palette::u32(ui::palette::kPink), 2.0f * s);
    dl->AddText(ImVec2(p0.x + padX, p0.y + padY), ui::palette::u32(ui::palette::kTealDark), buf);
    ImGui::PopFont();
}
} // namespace

bool init_d3d12(void* hwnd, ID3D12Device* device, ID3D12CommandQueue* command_queue, uint32_t num_frames_in_flight) {
#if defined(LCS_PLATFORM_WINDOWS)
    if (g_initialized || !hwnd || !device || !command_queue) return g_initialized;

    g_device = device;
    g_queue = command_queue;

    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    desc.NumDescriptors = kSrvHeapCapacity;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_imgui_srv_heap)))) {
        return false;
    }
    g_imgui_srv_stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g_imgui_srv_used_mask.fill(0);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.MouseDrawCursor = false;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ui::initTheme();

    ImGui_ImplWin32_Init(reinterpret_cast<HWND>(hwnd));

    ImGui_ImplDX12_InitInfo init_info{};
    init_info.Device = device;
    init_info.CommandQueue = command_queue;
    init_info.NumFramesInFlight = static_cast<int>(num_frames_in_flight);
    init_info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    init_info.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
    init_info.SrvDescriptorHeap = g_imgui_srv_heap.Get();
    init_info.SrvDescriptorAllocFn = imgui_srv_alloc;
    init_info.SrvDescriptorFreeFn = imgui_srv_free;

    if (!ImGui_ImplDX12_Init(&init_info)) {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imgui_srv_heap.Reset();
        return false;
    }

    // Defer load_all_real_assets() until first openGlobalMenu() so boot & main-menu initialization never touches the GPU queue.
    g_assets_loaded = false;
    g_initialized = true;
    g_prev_blocking = false;
    return true;
#else
    (void)hwnd; (void)device; (void)command_queue; (void)num_frames_in_flight;
    return false;
#endif
}

void shutdown() {
#if defined(LCS_PLATFORM_WINDOWS)
    if (!g_initialized) return;
    g_map_tex.resource.Reset();
    for (auto& c : g_char_tex) c.resource.Reset();
    for (auto& c : g_ctrl_tex) c.resource.Reset();
    g_logo_tex.resource.Reset();
    g_mm_bg_tex.resource.Reset();
    g_mm_toni_tex.resource.Reset();
    g_mm_logo_tex.resource.Reset();
    for (auto& r : g_radar_sprites) r.resource.Reset();
    g_prompt_textures.clear();
    g_assets_loaded = false;
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_imgui_srv_heap.Reset();
    g_device = nullptr;
    g_queue = nullptr;
    g_initialized = false;
    g_prev_blocking = false;
#endif
}

bool handle_win32_message(void* hwnd, uint32_t msg, uintptr_t wparam, intptr_t lparam) {
#if defined(LCS_PLATFORM_WINDOWS)
    if (!g_initialized) return false;

    const auto& tr = lcs::game::LCSTrainer::instance();
    const bool allow_global_menu = tr.is_in_gameplay() || tr.is_in_main_menu();

    if (msg == WM_KEYDOWN && (lparam & (1 << 30)) == 0) {
        // ESC during active gameplay opens the unified GTA 6-style Global Menu (JOGO hub)
        if (wparam == VK_ESCAPE && !ui::globalMenuOpen() && tr.is_in_gameplay()) {
            ui::openGlobalMenu(ui::GlobalTab::Jogo);
            ImGui::GetIO().ClearInputKeys();
            lcs::input::PCControls::instance().reset_all();
            lcs::input::InputSystem::instance().release_all_guest_inputs();
            g_prev_blocking = true;
            lcs::graphics::set_menu_active(true);
            return true;
        }
        // F2 shortcut opens directly to CONFIGURACOES (only once in Main Menu or Gameplay)
        if (wparam == VK_F2 && allow_global_menu) {
            ui::toggleGlobalMenu(ui::GlobalTab::Configuracoes);
            ImGui::GetIO().ClearInputKeys();
            const bool blocking = is_blocking_game_input();
            if (blocking) {
                lcs::input::PCControls::instance().reset_all();
                lcs::input::InputSystem::instance().release_all_guest_inputs();
            }
            g_prev_blocking = blocking;
            lcs::graphics::set_menu_active(blocking);
            return true;
        }
        // F5 shortcut opens directly to TRAINER (during Gameplay; opens Mods if on Main Menu)
        if (wparam == VK_F5 && allow_global_menu) {
            ui::toggleGlobalMenu(tr.is_in_gameplay() ? ui::GlobalTab::Trainer : ui::GlobalTab::Mods);
            ImGui::GetIO().ClearInputKeys();
            const bool blocking = is_blocking_game_input();
            if (blocking) {
                lcs::input::PCControls::instance().reset_all();
                lcs::input::InputSystem::instance().release_all_guest_inputs();
            }
            g_prev_blocking = blocking;
            lcs::graphics::set_menu_active(blocking);
            return true;
        }
        // F3: diagnostics panel; Ctrl+F3 copies the player's coordinates
        if (wparam == VK_F3 && tr.is_in_gameplay()) {
            if (GetKeyState(VK_CONTROL) & 0x8000) {
                lcs::ui_diag::copy_position(hwnd);
            } else {
                lcs::ui_diag::toggle();
            }
            return true;
        }
        if (wparam == VK_F6 && tr.is_in_gameplay()) {
            auto& mtr = lcs::game::LCSTrainer::instance();
            mtr.free_camera = !mtr.free_camera;
            mtr.push_notice(mtr.free_camera ? "Camera Livre: ON" : "Camera Livre: OFF");
            return true;
        }
    }

    if (is_blocking_game_input()) {
        ImGui_ImplWin32_WndProcHandler(reinterpret_cast<HWND>(hwnd), static_cast<UINT>(msg),
                                       static_cast<WPARAM>(wparam), static_cast<LPARAM>(lparam));
        return true;
    }

    // Keep ImGui key-up / focus state clean while closed without blocking game input
    if (msg == WM_KEYUP || msg == WM_SYSKEYUP || msg == WM_KILLFOCUS) {
        ImGui_ImplWin32_WndProcHandler(reinterpret_cast<HWND>(hwnd), static_cast<UINT>(msg),
                                       static_cast<WPARAM>(wparam), static_cast<LPARAM>(lparam));
    }
    return false;
#else
    (void)hwnd; (void)msg; (void)wparam; (void)lparam;
    return false;
#endif
}

bool is_blocking_game_input() {
    return ui::globalMenuBlocksInput() || lcs::game::LCSTrainer::instance().is_in_main_menu();
}

float menu_backdrop_blur() {
    return ui::globalMenuBackdropBlur();
}

bool has_visible_overlay() {
    // CRITICAL: Never invoke ImGui_ImplDX12_RenderDrawData during boot splash/Legal loading,
    // which would submit a synchronous command list while the game is loading textures/fonts!
    if (is_blocking_game_input()) return true;
    if (lcs::subtitles::has_active_items() || lcs::subtitles::has_active_hud_items()) return true;
    const auto& tr = lcs::game::LCSTrainer::instance();
    if (!tr.is_in_gameplay()) return false;
    return !tr.notices().empty() || lcs::settings::get().display_fps_counter > 0 || lcs::ui_diag::is_open();
}

void feed_gamepad_navigation_to_imgui(ImGuiIO& io) {
    struct NavBinding { ImGuiKey key; bool held; };
    const auto& inp = lcs::input::InputSystem::instance();
    // Use get_pad_axis (physical controller ONLY) so keyboard WASD (m_kb_axes) never triggers gamepad prompts!
    const float lx = inp.get_pad_axis(0, 0);
    const float ly = inp.get_pad_axis(0, 1);
    const float lt = inp.get_pad_axis(0, 4);
    const float rt = inp.get_pad_axis(0, 5);

    const bool active = is_blocking_game_input();
    const bool in_map_tab = ui::globalMenuOpen() && (ui::globalMenuActiveTab() == ui::GlobalTab::Mapa);
    const NavBinding bindings[] = {
        {ImGuiKey_Enter,      active && inp.is_joy_button_held(0, 0)},
        {ImGuiKey_Escape,     active && inp.is_joy_button_held(0, 1)},
        {ImGuiKey_X,          active && inp.is_joy_button_held(0, 2)},
        {ImGuiKey_Tab,        active && inp.is_joy_button_held(0, 3)},
        {ImGuiKey_Q,          active && inp.is_joy_button_held(0, 6)},
        {ImGuiKey_E,          active && inp.is_joy_button_held(0, 7)},
        {ImGuiKey_PageUp,     active && !in_map_tab && (lt > 0.45f)},
        {ImGuiKey_PageDown,   active && !in_map_tab && (rt > 0.45f)},
        {ImGuiKey_R,          active && in_map_tab && (inp.is_joy_button_held(0, 13) || inp.is_joy_button_held(0, 12))},
        {ImGuiKey_UpArrow,    active && (inp.is_joy_button_held(0, 8)  || (!in_map_tab && ly < -0.55f))},
        {ImGuiKey_DownArrow,  active && (inp.is_joy_button_held(0, 9)  || (!in_map_tab && ly >  0.55f))},
        {ImGuiKey_LeftArrow,  active && (inp.is_joy_button_held(0, 10) || (!in_map_tab && lx < -0.55f))},
        {ImGuiKey_RightArrow, active && (inp.is_joy_button_held(0, 11) || (!in_map_tab && lx >  0.55f))},
    };
    static bool s_prev[sizeof(bindings) / sizeof(bindings[0])] = {};
    for (size_t i = 0; i < sizeof(bindings) / sizeof(bindings[0]); ++i) {
        if (bindings[i].held != s_prev[i]) {
            s_prev[i] = bindings[i].held;
            io.AddKeyEvent(bindings[i].key, bindings[i].held);
        }
    }
}

void render_d3d12(ID3D12GraphicsCommandList* cmd_list) {
#if defined(LCS_PLATFORM_WINDOWS)
    if (!g_initialized || !cmd_list || !g_imgui_srv_heap || !has_visible_overlay()) return;

    const auto& tr = lcs::game::LCSTrainer::instance();
    const bool in_main_menu = tr.is_in_main_menu();

    if (!g_assets_loaded && (ui::globalMenuOpen() || in_main_menu || tr.is_in_gameplay())) {
        load_all_real_assets();
        g_assets_loaded = true;
    }

    ImGuiIO& io = ImGui::GetIO();
    // Always rely on the native Windows hardware cursor in menus to prevent double-cursor artifacts
    io.MouseDrawCursor = false;
    feed_gamepad_navigation_to_imgui(io);
    const bool hide_pad_mouse = is_blocking_game_input() &&
        lcs::game::LCSPrompts::instance().active_device() != lcs::game::PromptDevice::KeyboardMouse;
    if (hide_pad_mouse) {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    } else {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    }
    lcs::graphics::sync_menu_cursor_visibility();

    age_retired_textures();
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    // Keep io.DisplaySize matched to Win32 client rect so io.MousePos and InputEventsQueue
    // remain 1:1 with the OS cursor, and apply swapchain supersampling via DisplayFramebufferScale.
    {
        const auto& rb = lcs::graphics::RenderBridge::instance();
        const float sw = static_cast<float>(rb.get_surface_width());
        const float sh = static_cast<float>(rb.get_surface_height());
        if (sw > 64.0f && sh > 64.0f && io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f) {
            io.DisplayFramebufferScale = ImVec2(sw / io.DisplaySize.x, sh / io.DisplaySize.y);
        } else {
            io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        }
    }
    ImGui::NewFrame();
    if (hide_pad_mouse) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }

    if (!ui::globalMenuOpen() && !in_main_menu) {
        lcs::subtitles::draw_overlay(ImGui::GetBackgroundDrawList(), io.DisplaySize.x, io.DisplaySize.y);
    }
    if (ui::globalMenuOpen()) {
        ui::drawGlobalMenu();
    }
    if (!ui::globalMenuOpen() && in_main_menu) {
        ui::drawMainMenu();
    }
    ui::drawNotices();
    if (!in_main_menu || ui::globalMenuOpen()) {
        draw_fps_counter();
    }
    lcs::ui_diag::record_frame(io.DeltaTime);
    if (!ui::globalMenuOpen() && !in_main_menu) {
        lcs::ui_diag::draw();
    }

    // Sync window cursor / input lock if the menu closed itself via ESC / Continuar
    const bool now_blocking = is_blocking_game_input();
    if (now_blocking != g_prev_blocking) {
        g_prev_blocking = now_blocking;
        lcs::graphics::set_menu_active(now_blocking);
        if (!now_blocking) {
            io.ClearInputKeys();
        }
    }

    ImGui::Render();
    ID3D12DescriptorHeap* heaps[] = {g_imgui_srv_heap.Get()};
    cmd_list->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), cmd_list);
#else
    (void)cmd_list;
#endif
}

} // namespace lcs::ui_overlay

namespace ui::assets {

const RealTexture& mapTexture() {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_map_tex.tex;
#else
    static RealTexture empty{}; return empty;
#endif
}

const RealTexture& characterTexture(int idx) {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_char_tex[std::clamp(idx, 0, 3)].tex;
#else
    (void)idx; static RealTexture empty{}; return empty;
#endif
}

const RealTexture& controllerTexture(int idx) {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_ctrl_tex[std::clamp(idx, 0, 4)].tex;
#else
    (void)idx; static RealTexture empty{}; return empty;
#endif
}

const RealTexture& logoTexture() {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_logo_tex.tex;
#else
    static RealTexture empty{}; return empty;
#endif
}

const RealTexture& mainMenuBgTexture() {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_mm_bg_tex.tex;
#else
    static RealTexture empty{}; return empty;
#endif
}

const RealTexture& mainMenuToniTexture() {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_mm_toni_tex.tex;
#else
    static RealTexture empty{}; return empty;
#endif
}

const RealTexture& mainMenuLogoTexture() {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_mm_logo_tex.tex;
#else
    static RealTexture empty{}; return empty;
#endif
}

const CharacterArt& characterArt(Character who) {
#if defined(LCS_PLATFORM_WINDOWS)
    const int i = static_cast<int>(who);
    static CharacterArt empty{};
    if (i < 0 || i >= static_cast<int>(Character::Count)) return empty;
    return lcs::ui_overlay::load_character_art(who);
#else
    (void)who; static CharacterArt empty{}; return empty;
#endif
}

const RealTexture& saveThumbTexture(int slot) {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::load_save_thumb(slot);
#else
    (void)slot; static RealTexture empty{}; return empty;
#endif
}

const RealTexture& skylineTexture() {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_skyline_tex.tex;
#else
    static RealTexture empty{}; return empty;
#endif
}

const RealTexture& loadingScreenTexture(int idx) {
#if defined(LCS_PLATFORM_WINDOWS)
    return lcs::ui_overlay::g_loading_tex[((idx % 4) + 4) % 4].tex;
#else
    (void)idx; static RealTexture empty{}; return empty;
#endif
}

const RealTexture& menuIconTexture(MenuIcon icon) {
#if defined(LCS_PLATFORM_WINDOWS)
    const int i = static_cast<int>(icon);
    if (i >= 0 && i < static_cast<int>(MenuIcon::Count)) return lcs::ui_overlay::g_menu_icons[i].tex;
    static RealTexture empty{}; return empty;
#else
    (void)icon; static RealTexture empty{}; return empty;
#endif
}

const RealTexture& radarSprite(int spriteId) {
#if defined(LCS_PLATFORM_WINDOWS)
    if (spriteId >= 0 && spriteId < 64) return lcs::ui_overlay::g_radar_sprites[spriteId].tex;
    static RealTexture empty{}; return empty;
#else
    (void)spriteId; static RealTexture empty{}; return empty;
#endif
}

// Prompt key for a Win32 virtual key: the Kenney PNG name where one exists, else the key's name
// (drawn as a text label).
static std::string kbPromptKey(int vk) {
    switch (vk) {
    case 1: return "LMB";
    case 2: return "RMB";
    case 8: return "BACKSPACE";
    case 9: return "TAB";
    case 13: return "ENTER";
    case 16: case 160: case 161: return "SHIFT";
    case 27: return "ESC";
    case 32: return "SPACE";
    default: return ui::keyDisplayName(vk);
    }
}

std::string promptKeyForVk(int vk) {
    return kbPromptKey(vk);
}

std::string promptKeyForToken(int platformPreset, const char* token) {
    std::string key;
    for (const char* p = token ? token : ""; *p; ++p) {
        if (*p != ' ') key.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(*p))));
    }
    // "=KEY": a key already resolved (lcs_subtitles' per-sentence prompts), shown as it is.
    if (!key.empty() && key[0] == '=') return key.substr(1);
    auto is = [&key](std::initializer_list<const char*> names) {
        for (const char* n : names) {
            if (key == n) return true;
        }
        return false;
    };

    // The GXT help texts name pad buttons as the Android pad layout uses them: L1 is the action
    // button (sub-missions, phone, pickups, tickets), R1 targets on foot and is the handbrake in a
    // vehicle, the face buttons sprint / accelerate (cross), jump / brake (square), fire (circle) and
    // enter (triangle). The key or button that does that here depends on where the player is, on the
    // pad layout and, on keyboard, on the user's bindings.
    const auto& pc = lcs::input::PCControls::instance();
    const bool veh = pc.in_vehicle();
    const bool menu = pc.in_menu();

    if (platformPreset == 3) {
        const auto& b = pc.keybinds();
        if (is({"ACCEL", "DRIVE", "VEHICLE_ACCELERATE"})) return kbPromptKey(b.move_forward);
        if (is({"BRAKE", "VEHICLE_BRAKE"})) return kbPromptKey(b.move_backward);
        if (is({"HANDBRAKE", "VEHICLE_HANDBRAKE"})) return kbPromptKey(b.jump);
        if (is({"BTNA", "BTNALARGE", "CROSS"})) return kbPromptKey(menu ? b.menu_enter : (veh ? b.move_forward : b.sprint));
        if (is({"BTNB", "BTNBLARGE", "CIRCLE"})) return kbPromptKey(menu ? b.menu_back : b.fire);
        if (is({"BTNX", "BTNXLARGE", "SQUARE"})) return kbPromptKey(veh ? b.move_backward : b.jump);
        if (is({"BTNY", "BTNYLARGE", "TRIANGLE", "CAR", "BOATIN", "EXIT", "DOOR", "GETINCAR", "GETONBIKE", "EXITVEH"}))
            return kbPromptKey(b.enter_vehicle);
        if (is({"FIRE", "ATTACK", "PUNCH", "THROW", "HOSE", "PEDFIRE", "PED_FIREWEAPON", "EXPLOSION"})) return kbPromptKey(b.fire);
        if (is({"SPRINT", "PED_SPRINT"})) return kbPromptKey(b.sprint);
        if (is({"JUMP", "PED_JUMPING"})) return kbPromptKey(b.jump);
        // L3 / R3 / look behind: the crouch key, which looks behind (LCS has no crouch).
        if (is({"CROUCH", "BTNL3", "L3", "BTNR3", "R3", "LOOKBEHIND"})) return kbPromptKey(b.crouch);
        if (is({"HORN", "SIREN", "VEHICLE_HORN"})) return kbPromptKey(b.horn);
        // L1: in a vehicle the horn raises it too (taxi, vigilante, fire, ambulance sub-missions).
        if (is({"BTNL1", "SUBMISSIONS", "PHONE", "BUY", "SWAP"})) return kbPromptKey(veh ? b.horn : b.sub_mission);
        if (is({"CAMERA"})) return kbPromptKey(b.camera_mode);
        if (is({"BTNR1", "PILL"})) return kbPromptKey(veh ? b.jump : b.aim);
        if (is({"LOCKON", "LOCKONCENTRE", "LOCKONLEFT", "LOCKONRIGHT", "SHOOTCAM"})) return kbPromptKey(b.aim);
        if (is({"PREVWEAPON", "NEXTWEAPON"})) return "SCROLL";
        if (is({"BTNL2", "LEFT"})) return kbPromptKey(veh ? b.look_left : (key == "LEFT" ? b.prev_weapon : b.crouch));
        if (is({"BTNR2", "RIGHT"})) return kbPromptKey(veh ? b.look_right : (key == "RIGHT" ? b.next_weapon : b.crouch));
        if (is({"BTNLEFTSTICK", "LANALOG", "LSTICK", "TANKLEFT", "TANKRIGHT", "GO_FORWARD", "GO_BACK", "GO_LEFT", "GO_RIGHT"}))
            return kbPromptKey(b.move_forward);
        if (is({"BTNRIGHTSTICK", "RANALOG", "RSTICK"})) return "MOUSE";
        // D-pad up / down zoom the aiming cameras (the mouse wheel) and move the camera on foot; down
        // is the horn in a vehicle. Left / right switch weapons on foot, the radio in a vehicle.
        if (is({"BTNDDOWN", "DPADDOWN"})) return veh ? kbPromptKey(b.horn) : std::string("SCROLL");
        if (is({"BTNDUP", "DPADUP", "DPAD", "BTNDPAD"})) return "SCROLL";
        if (is({"BTNDLEFT", "DPADLEFT"})) return veh ? std::string("SCROLL") : kbPromptKey(b.prev_weapon);  // wheel: previous station
        if (is({"BTNDRIGHT", "DPADRIGHT"})) return kbPromptKey(veh ? b.radio_next : b.next_weapon);
        return key;
    }

    const bool ps = (platformPreset == 1 || platformPreset == 2);
    const bool xb = (platformPreset == 0);
    auto pick = [&](const char* p, const char* x, const char* s) { return std::string(ps ? p : (xb ? x : s)); };
    // Modern layout (lcs_free_aim's CPad::UpdatePads hook, InputSystem::remap_physical_pad): the
    // triggers accelerate / brake in a vehicle and aim / fire on foot; in a vehicle L3 is the horn and
    // the sub-mission button, L1 the radio and the D-pad looks left / right.
    const bool modern = !menu && !lcs::input::InputSystem::instance().classic_ps2_triggers();
    const std::string south = pick("X", "A", "B"), east = pick("CIRCLE", "B", "A");
    const std::string west = pick("SQUARE", "X", "Y"), north = pick("TRIANGLE", "Y", "X");
    const std::string l1 = pick("L1", "LB", "L"), r1 = pick("R1", "RB", "R");
    const std::string l2 = pick("L2", "LT", "ZL"), r2 = pick("R2", "RT", "ZR");
    const std::string dpad = "D-PAD";
    if (is({"ACCEL", "DRIVE", "VEHICLE_ACCELERATE"})) return modern ? r2 : south;
    if (is({"BRAKE", "VEHICLE_BRAKE"})) return modern ? l2 : west;
    if (is({"HANDBRAKE", "VEHICLE_HANDBRAKE"})) return r1;
    if (is({"BTNA", "BTNALARGE", "CROSS"})) return (modern && veh) ? r2 : south;
    if (is({"BTNX", "BTNXLARGE", "SQUARE"})) return (modern && veh) ? l2 : west;
    if (is({"BTNB", "BTNBLARGE", "CIRCLE", "FIRE", "ATTACK", "PUNCH", "THROW", "HOSE", "PEDFIRE", "PED_FIREWEAPON", "EXPLOSION"}))
        return (modern && !veh) ? r2 : east;
    if (is({"BTNY", "BTNYLARGE", "TRIANGLE", "CAR", "BOATIN", "EXIT", "DOOR", "GETINCAR", "GETONBIKE", "EXITVEH"})) return north;
    if (is({"SPRINT", "PED_SPRINT"})) return south;
    if (is({"JUMP", "PED_JUMPING"})) return west;
    if (is({"CROUCH", "BTNL3", "L3", "HORN", "SIREN", "VEHICLE_HORN"})) return "L3";
    if (is({"BTNR3", "R3", "LOOKBEHIND"})) return "R3";
    if (is({"BTNL1", "SUBMISSIONS", "PHONE", "BUY", "SWAP"})) return (modern && veh) ? std::string("L3") : l1;
    if (is({"CAMERA"})) return pick("SELECT", "VIEW", "MINUS");
    if (is({"BTNR1", "PILL", "LOCKON", "LOCKONCENTRE", "LOCKONLEFT", "LOCKONRIGHT", "SHOOTCAM"})) return (modern && !veh) ? l2 : r1;
    if (is({"PREVWEAPON", "NEXTWEAPON", "LEFT", "RIGHT"})) return dpad;
    if (is({"BTNL2"})) return (modern && veh) ? dpad : l2;
    if (is({"BTNR2"})) return (modern && veh) ? dpad : (modern ? std::string("R3") : r2);
    if (is({"BTNLEFTSTICK", "LANALOG", "LSTICK", "TANKLEFT", "TANKRIGHT", "GO_FORWARD", "GO_BACK", "GO_LEFT", "GO_RIGHT"}))
        return ps ? std::string("L") : std::string("LS");
    if (is({"BTNRIGHTSTICK", "RANALOG", "RSTICK"})) return ps ? std::string("R") : std::string("RS");
    if (is({"BTNDLEFT", "DPADLEFT", "BTNDRIGHT", "DPADRIGHT"})) return (modern && veh) ? l1 : dpad;
    if (is({"BTNDDOWN", "DPADDOWN", "BTNDUP", "DPADUP", "DPAD", "BTNDPAD"})) return dpad;
    return key;
}

const RealTexture& inputPromptTexture(int platformPreset, const char* token) {
    static const RealTexture empty{};
#if defined(LCS_PLATFORM_WINDOWS)
    if (!token || !*token) return empty;
    std::string k;
    for (const char* p = token; *p; ++p) {
        if (*p != ' ') k.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(*p))));
    }

    // Platform-independent radar & HUD tutorial icons embedded directly from touch_fe/
    if (k.rfind("RADAR", 0) == 0 || k == "*HUD_TUT_TICK" || k == "HUD_TUT_TICK" || k == "ZOOMIN" || k == "ZOOMOUT") {
        const auto it = lcs::ui_overlay::g_prompt_textures.find(k);
        if (it != lcs::ui_overlay::g_prompt_textures.end()) return it->second.tex;
    }

    k = promptKeyForToken(platformPreset, k.c_str());

    const char* fname = nullptr;
    if (platformPreset == 0) { // Xbox (Monochrome Outline)
        if (k == "VIEW") fname = "xbox_button_view_outline.png";
        else if (k == "MENU") fname = "xbox_button_menu_outline.png";
        else if (k == "LT") fname = "xbox_lt_outline.png";
        else if (k == "LB") fname = "xbox_lb_outline.png";
        else if (k == "RT") fname = "xbox_rt_outline.png";
        else if (k == "RB") fname = "xbox_rb_outline.png";
        else if (k == "D-PAD") fname = "xbox_dpad_none.png";
        else if (k == "LS") fname = "xbox_ls_outline.png";
        else if (k == "RS") fname = "xbox_rs_outline.png";
        else if (k == "L3") fname = "xbox_stick_l_press.png";
        else if (k == "R3") fname = "xbox_stick_r_press.png";
        else if (k == "A") fname = "xbox_button_a_outline.png";
        else if (k == "B") fname = "xbox_button_b_outline.png";
        else if (k == "X") fname = "xbox_button_x_outline.png";
        else if (k == "Y") fname = "xbox_button_y_outline.png";
    } else if (platformPreset == 1 || platformPreset == 2) { // PS5 / PS2 (Monochrome Outline)
        if (k == "TOUCHPAD") fname = "playstation5_touchpad_outline.png";
        else if (k == "OPTIONS") fname = "playstation5_button_options_outline.png";
        else if (k == "SELECT") fname = "playstation3_button_select_outline.png";
        else if (k == "START") fname = "playstation3_button_start_outline.png";
        else if (k == "L1") fname = "playstation_trigger_l1_outline.png";
        else if (k == "L2") fname = "playstation_trigger_l2_outline.png";
        else if (k == "R1") fname = "playstation_trigger_r1_outline.png";
        else if (k == "R2") fname = "playstation_trigger_r2_outline.png";
        else if (k == "D-PAD") fname = "playstation_dpad_none.png";
        else if (k == "L") fname = "playstation_stick_l.png";
        else if (k == "R") fname = "playstation_stick_r.png";
        else if (k == "L3") fname = "playstation_button_l3_outline.png";
        else if (k == "R3") fname = "playstation_button_r3_outline.png";
        else if (k == "X") fname = "playstation_button_cross_outline.png";
        else if (k == "CIRCLE") fname = "playstation_button_circle_outline.png";
        else if (k == "SQUARE") fname = "playstation_button_square_outline.png";
        else if (k == "TRIANGLE") fname = "playstation_button_triangle_outline.png";
    } else if (platformPreset == 4) { // Nintendo Switch
        if (k == "MINUS") fname = "switch_button_minus.png";
        else if (k == "PLUS") fname = "switch_button_plus.png";
        else if (k == "L") fname = "switch_button_l.png";
        else if (k == "ZL") fname = "switch_button_zl.png";
        else if (k == "R") fname = "switch_button_r.png";
        else if (k == "ZR") fname = "switch_button_zr.png";
        else if (k == "D-PAD") fname = "switch_dpad.png";
        else if (k == "LS") fname = "switch_stick_l.png";
        else if (k == "RS") fname = "switch_stick_r.png";
        else if (k == "L3") fname = "switch_stick_l_press.png";
        else if (k == "R3") fname = "switch_stick_r_press.png";
        else if (k == "A") fname = "switch_button_a.png";
        else if (k == "B") fname = "switch_button_b.png";
        else if (k == "X") fname = "switch_button_x.png";
        else if (k == "Y") fname = "switch_button_y.png";
    }

    if (!fname) { // Keyboard & Mouse (and fallback footer tokens)
        if (k == "M") fname = "keyboard_m.png";
        else if (k == "R") fname = "keyboard_r.png";
        else if (k == "SHIFT") fname = "keyboard_shift.png";
        else if (k == "W") fname = "keyboard_w.png";
        else if (k == "A") fname = "keyboard_a.png";
        else if (k == "S") fname = "keyboard_s.png";
        else if (k == "D") fname = "keyboard_d.png";
        else if (k == "F") fname = "keyboard_f.png";
        else if (k == "C") fname = "keyboard_c.png";
        else if (k == "H") fname = "keyboard_h.png";
        else if (k == "Q") fname = "keyboard_q.png";
        else if (k == "E") fname = "keyboard_e.png";
        else if (k == "V") fname = "keyboard_v.png";
        else if (k == "X") fname = "keyboard_x.png";
        else if (k == "SPACE") fname = "keyboard_space.png";
        else if (k == "ESC") fname = "keyboard_escape.png";
        else if (k == "ENTER") fname = "keyboard_enter.png";
        else if (k == "TAB") fname = "keyboard_tab.png";
        else if (k == "BACKSPACE") fname = "keyboard_backspace.png";
        else if (k == "LMB") fname = "mouse_left.png";
        else if (k == "RMB") fname = "mouse_right.png";
        else if (k == "SCROLL") fname = "mouse_scroll.png";
        else if (k == "MOUSE") fname = "mouse_move.png";
    }
    if (!fname) return empty;
    const auto it = lcs::ui_overlay::g_prompt_textures.find(fname);
    return (it != lcs::ui_overlay::g_prompt_textures.end()) ? it->second.tex : empty;
#else
    (void)platformPreset; (void)token;
    return empty;
#endif
}

} // namespace ui::assets
