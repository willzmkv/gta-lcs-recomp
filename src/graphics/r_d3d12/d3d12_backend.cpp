#if defined(LCS_ENABLE_D3D12)

#include "d3d12_backend.h"
#include "graphics/async_resource_releaser.h"
#include "graphics/fsr/fsr.h"
#include "graphics/fsr/scene_motion.h"
#include "graphics/range_allocator.h"
#include "graphics/scene_target.h"
#include "graphics/texture_pipeline.h"
#include "ui/imgui_overlay.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include "fidelityfx/api/include/dx12/ffx_api_dx12.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace lcs::graphics::d3d12 {

namespace {

constexpr uint32_t kFrameCount = 3;
constexpr uint32_t kMaxSamplers = 8;
constexpr size_t   kUploadBytesPerFrame = 96ULL * 1024 * 1024;
constexpr uint32_t kMaxCpuTextures = 16384;
constexpr uint32_t kPersistentSrvSlots = 196608; // 24,576 persistent 8-SRV tables across frames
constexpr uint32_t kSrvPerFrame = 65536;         // per-frame dynamic tables (PS2 PP / UI / Video)
constexpr uint32_t kMaxDsvDescriptors = 32;
constexpr uint32_t kSceneDsvSlot = 1;
constexpr size_t   kStaticVramChunkBytes = 32ULL * 1024 * 1024;
constexpr size_t   kStaticVramMaxBytes = 384ULL * 1024 * 1024;
// The id-indexed pointer tables (tex_ptrs, prog_ptrs, raw_gpu_bufs) only cover ids below this: GL names the game
// binds without generating them can be anything (it binds 0x3F000000, a float 0.5, as its model env map when that
// texture has no implementation), and one such id grew tex_ptrs to a billion entries (8 GB). Ids above it are
// found in the maps instead.
constexpr uint32_t kDenseIdLimit = 1u << 20;
constexpr uint32_t kSamplerTablesPerSet = 9;   // 3 AddressU x 3 AddressV
constexpr uint32_t kSamplerSets = 5;           // trilinear, anisotropic 2x/4x/8x/16x
constexpr uint32_t kSamplerHeapSize = 2 * kSamplerSets * kSamplerTablesPerSet * 8; // the second half: with the upscaler's mip bias

struct FenceEventHandle {
    HANDLE handle = nullptr;
    ~FenceEventHandle() { reset(); }
    void reset(HANDLE new_handle = nullptr) {
        if (handle) CloseHandle(handle);
        handle = new_handle;
    }
};

struct D3D12ProgramEntry {
    ComPtr<ID3DBlob> vs_bytecode;
    ComPtr<ID3DBlob> ps_bytecode;
    std::vector<AttribLayout> attribs;
    std::string vs_preprocessed;
    std::string fs_preprocessed;
    std::unordered_map<std::string, int32_t> bound_attribs;
    fsr::ProgramInfo matrices; // for the upscaler
    mutable std::unordered_map<uint32_t, ComPtr<ID3DBlob>> vs_variants;
    bool valid = false;
};

struct D3D12TextureEntry {
    ComPtr<ID3D12Resource> resource;
    uint32_t cpu_slot = 0;
    uint32_t dsv_slot = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mip_levels = 1;  // >1: full chain packed in the staging pixels (build_mip_chain)
    bool is_depth = false;
    bool in_srv_state = false;
    bool in_dsv_state = false;
    bool pending_upload = false;
    bool full_upload = true;
    int32_t sub_x = 0;
    int32_t sub_y = 0;
    uint32_t sub_w = 0;
    uint32_t sub_h = 0;
    uint32_t wrap_s = 0;
    uint32_t wrap_t = 0;
    uint32_t srv_gen = 1;
    std::vector<uint8_t> rgba_staging;
    // Decoded pixels shared with the texture pipeline's cache (used when rgba_staging is empty)
    std::shared_ptr<const std::vector<uint8_t>> rgba_shared;
    // Pending asynchronous decode (texture_pipeline.h); attached at the next upload flush
    std::shared_ptr<lcs::graphics::TextureJob> async_job;
};

struct PSOKey {
    uint32_t prog_id = 0;
    uint8_t blend_enabled = 0;
    uint8_t depth_test = 0;
    uint8_t depth_write = 1;
    uint8_t stencil_enable = 0;
    uint8_t cull_enabled = 0;
    uint8_t color_mask = 0xF;
    uint8_t topology_type = 3; // D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
    uint8_t depth_only_fbo = 0;
    uint8_t samples = 1;
    uint8_t polygon_offset_fill = 0;
    uint8_t stencil_read_mask = 0xFF;
    uint8_t stencil_write_mask = 0xFF;
    uint8_t attr_native_mask = 0;
    std::array<uint8_t, 8> attr_dxgi_formats{};
    int32_t polygon_offset_units = 0;
    uint32_t polygon_offset_factor_bits = 0;
    uint32_t blend_src_rgb = 1;
    uint32_t blend_dst_rgb = 0;
    uint32_t blend_src_alpha = 1;
    uint32_t blend_dst_alpha = 0;
    uint32_t blend_eq_rgb = 0x8006;
    uint32_t blend_eq_alpha = 0x8006;
    uint32_t depth_func = 0x0201;
    uint32_t stencil_func = 0x0207;
    uint32_t stencil_sfail = 0x1E00;
    uint32_t stencil_zfail = 0x1E00;
    uint32_t stencil_zpass = 0x1E00;
    uint32_t cull_mode = 0x0405;
    uint32_t front_face = 0x0901;

    bool operator==(const PSOKey& o) const = default;
};

struct PSOKeyHash {
    size_t operator()(const PSOKey& k) const noexcept {
        size_t h = std::hash<uint32_t>{}(k.prog_id);
        auto mix_u = [&](uint32_t v) {
            h ^= std::hash<uint32_t>{}(v) + 0x9e3779b9u + (h << 6) + (h >> 2);
        };
        mix_u((k.blend_enabled << 0) | (k.depth_test << 1) | (k.depth_write << 2) |
              (k.stencil_enable << 3) | (k.cull_enabled << 4) | (k.color_mask << 5) |
              (k.topology_type << 9) | (static_cast<uint32_t>(k.depth_only_fbo) << 11) |
              (static_cast<uint32_t>(k.stencil_read_mask) << 12) |
              (static_cast<uint32_t>(k.stencil_write_mask) << 20));
        mix_u(k.attr_native_mask | (static_cast<uint32_t>(k.samples) << 8));
        mix_u(static_cast<uint32_t>(k.attr_dxgi_formats[0]) |
              (static_cast<uint32_t>(k.attr_dxgi_formats[1]) << 8) |
              (static_cast<uint32_t>(k.attr_dxgi_formats[2]) << 16) |
              (static_cast<uint32_t>(k.attr_dxgi_formats[3]) << 24));
        mix_u(static_cast<uint32_t>(k.attr_dxgi_formats[4]) |
              (static_cast<uint32_t>(k.attr_dxgi_formats[5]) << 8) |
              (static_cast<uint32_t>(k.attr_dxgi_formats[6]) << 16) |
              (static_cast<uint32_t>(k.attr_dxgi_formats[7]) << 24));
        mix_u(k.blend_src_rgb);
        mix_u(k.blend_dst_rgb);
        mix_u(k.blend_src_alpha);
        mix_u(k.blend_dst_alpha);
        mix_u(k.blend_eq_rgb);
        mix_u(k.blend_eq_alpha);
        mix_u(k.depth_func);
        mix_u(k.stencil_func);
        mix_u(k.stencil_sfail);
        mix_u(k.stencil_zfail);
        mix_u(k.stencil_zpass);
        mix_u(k.cull_mode);
        mix_u(k.front_face);
        mix_u(k.polygon_offset_fill);
        mix_u(static_cast<uint32_t>(k.polygon_offset_units));
        mix_u(k.polygon_offset_factor_bits);
        return h;
    }
};

struct D3D12State {
    ComPtr<IDXGIFactory6> factory;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> command_queue;
    ComPtr<IDXGISwapChain3> swap_chain;
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    ComPtr<ID3D12DescriptorHeap> dsv_heap;
    ComPtr<ID3D12DescriptorHeap> cpu_srv_heap;
    ComPtr<ID3D12DescriptorHeap> gpu_srv_heap;
    ComPtr<ID3D12DescriptorHeap> sampler_heap;
    UINT sampler_descriptor_size = 0;
    ComPtr<ID3D12RootSignature> root_signature;

    std::array<ComPtr<ID3D12Resource>, kFrameCount> render_targets;
    ComPtr<ID3D12Resource> depth_stencil;
    std::array<ComPtr<ID3D12CommandAllocator>, kFrameCount> command_allocators;
    ComPtr<ID3D12GraphicsCommandList> command_list;

    ComPtr<ID3D12Resource> upload_ring;
    uint8_t* upload_ring_mapped = nullptr;
    std::array<size_t, kFrameCount> upload_cursors{};
    std::array<uint32_t, kFrameCount> srv_cursors{};

    ComPtr<ID3D12Fence> fence;
    std::array<uint64_t, kFrameCount> fence_values{};
    uint64_t next_fence_value = 1;
    FenceEventHandle fence_event;
    HANDLE frame_latency_waitable = nullptr;

    uint32_t rtv_descriptor_size = 0;
    uint32_t dsv_descriptor_size = 0;
    uint32_t srv_descriptor_size = 0;
    uint32_t frame_index = 0;
    uint32_t width = 1280;
    uint32_t height = 720;
    uint32_t bound_fbo = 0;
    uint32_t fbo_color_tex_id = 0;
    uint32_t fbo_depth_tex_id = 0;
    uint32_t fbo_width = 1024;
    uint32_t fbo_height = 1024;
    uint32_t next_dsv_slot = 2; // slot 0: the main depth buffer, slot 1: the scene target's (kSceneDsvSlot)

    // The 3D scene's own target (anti-aliasing, render scale), reduced into the back buffer by
    // resolve_d3d12_scene() before the HUD. None when both options are off.
    gfx::SceneQuality scene_requested{};
    gfx::SceneQuality scene_fallback{};  // without the upscaler, when it is not available
    gfx::SceneQuality scene{};           // what the graphics card could hold
    gfx::SceneQuality scene_built_for{}; // the request and the size the targets were made for
    uint32_t scene_built_w = 0;
    uint32_t scene_built_h = 0;
    ComPtr<ID3D12Resource> scene_color;    // at rest: render target
    ComPtr<ID3D12Resource> scene_depth;
    ComPtr<ID3D12Resource> scene_resolved; // one sample per pixel, still at the render scale; at rest: shader resource
    uint32_t scene_srv_slot = 0;
    ComPtr<ID3D12PipelineState> scene_downscale_pso;
    bool scene_open = false;               // this frame still draws to it
    float scene_scale_x = 1.0f, scene_scale_y = 1.0f; // the target's size over the window's
    fsr::Jitter scene_jitter{};            // the upscaler's offset of this frame, in the target's pixels
    float upscaler_sharpness = 0.0f;
    bool scene_expected = false;           // the last frame had a 3D camera: menus are drawn at the window's size
    gfx::PixelRect content{};              // where the game's picture is in the window (empty: everywhere)
    gfx::PixelRect thumb_src{};
    float exposure = 1.0f;
    ComPtr<ID3D12PipelineState> exposure_pso;
    float color_grade_brightness = 1.0f;
    float color_grade_contrast = 1.12f;
    float color_grade_saturation = 1.24f;
    D3D12_VIEWPORT current_viewport{0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 1.0f};
    D3D12_RECT current_scissor{0, 0, 1280, 720};

    bool initialized = false;
    bool frame_recording = false;
    bool device_lost = false;
    HWND window = nullptr;
    bool cleared_this_frame = false;
    bool tearing_supported = false;

    uint32_t next_cpu_srv_slot = 1; // slot 0 reserved for 1x1 white fallback
    std::vector<uint32_t> free_cpu_srv_slots;
    std::array<std::vector<ComPtr<ID3D12Resource>>, kFrameCount> retired_resources;
    // Plain RGBA8 textures (and whether they are in the shader-resource state), recycled
    // into g_tex_pool once the GPU is done with this frame slot.
    std::array<std::vector<std::pair<ComPtr<ID3D12Resource>, bool>>, kFrameCount> retired_color_textures;
    std::array<std::vector<uint32_t>, kFrameCount> retired_srv_slots;
    std::vector<uint32_t> async_textures;  // textures with a pending TextureJob
    std::unordered_map<uint32_t, D3D12ProgramEntry> programs;
    std::unordered_map<uint32_t, D3D12TextureEntry> textures;
    std::vector<uint32_t> pending_texture_uploads;
    std::unordered_map<PSOKey, ComPtr<ID3D12PipelineState>, PSOKeyHash> pso_cache;
    struct FastPsoEntry {
        PSOKey key{};
        ID3D12PipelineState* pso = nullptr;
        bool valid = false;
    };
    static constexpr size_t kFastPsoCacheSize = 256;
    std::array<FastPsoEntry, kFastPsoCacheSize> fast_pso_cache{};
    struct FastVaoEntry {
        uint32_t prog_id = 0;
        uint32_t vao_id = 0;
        uint64_t vao_gen = 0;
        uint64_t default_attr_seq = 0;
        bool valid = false;
        bool can_native = false;
        uint8_t native_mask = 0;
        std::array<uint8_t, 8> native_fmts{};
        std::array<uint32_t, 8> attr_eff_strides{};
        std::array<uint32_t, 8> attr_nat_strides{};
    };
    static constexpr size_t kFastVaoCacheSize = 512;
    std::array<FastVaoEntry, kFastVaoCacheSize> fast_vao_cache{};
    struct FastStatePsoEntry {
        uint32_t prog_id = 0;
        uint64_t state_seq = 0;
        uint8_t target = 0; // 1: the shadow map; otherwise the main target's sample count, doubled
        uint8_t topo_type = 0;
        uint8_t attr_native_mask = 0;
        std::array<uint8_t, 8> attr_dxgi_formats{};
        ID3D12PipelineState* pso = nullptr;
        bool valid = false;
    };
    static constexpr size_t kFastStatePsoCacheSize = 512;
    std::array<FastStatePsoEntry, kFastStatePsoCacheSize> fast_state_pso_cache{};

    // Reusable scratch vectors to avoid per-draw heap allocations
    std::vector<float> scratch_verts;
    std::vector<uint32_t> scratch_indices;

    // Per-command-list redundant draw state & SRV table cache
    struct SrvTableKey {
        std::array<uint32_t, kMaxSamplers> slots{};
        std::array<uint32_t, kMaxSamplers> gens{};
        bool operator==(const SrvTableKey& o) const { return slots == o.slots && gens == o.gens; }
    };
    struct SrvTableKeyHash {
        size_t operator()(const SrvTableKey& k) const noexcept {
            uint64_t h = 14695981039346656037ULL;
            for (size_t i = 0; i < kMaxSamplers; ++i) {
                h ^= k.slots[i];
                h *= 1099511628211ULL;
                h ^= k.gens[i];
                h *= 1099511628211ULL;
            }
            return static_cast<size_t>(h);
        }
    };
    struct StaticVramChunk {
        ComPtr<ID3D12Resource> resource;
        D3D12_GPU_VIRTUAL_ADDRESS gpu_base = 0;
        RangeAllocator ranges{kStaticVramChunkBytes};
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    };
    // Part of a chunk whose buffer is gone, free again once the GPU has passed `fence_value`.
    struct RetiredStaticRange {
        uint64_t fence_value = 0;
        uint32_t chunk_idx = 0;
        size_t offset = 0;
        size_t bytes = 0;
    };
    struct RawGpuBufEntry {
        uint64_t version = 0;
        uint32_t chunk_idx = UINT32_MAX;
        D3D12_GPU_VIRTUAL_ADDRESS static_gpu_va = 0;
        size_t static_size = 0;
        uint64_t dyn_frame_seq = 0;
        D3D12_GPU_VIRTUAL_ADDRESS dyn_gpu_va = 0;
        size_t dyn_size = 0;
        uint64_t refused_at = 0; // static_vram_releases when the full pool sent this buffer to the frame's uploads
    };
    struct EboBoundsKey {
        uint32_t ebo_id = 0;
        uint64_t ebo_ver = 0;
        uint64_t byte_off = 0;
        uint32_t count = 0;
        uint32_t idx_type = 0;
        bool operator==(const EboBoundsKey& o) const = default;
    };
    struct EboBoundsHash {
        size_t operator()(const EboBoundsKey& k) const noexcept {
            uint64_t h = 14695981039346656037ULL;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ULL; };
            mix(k.ebo_id); mix(k.ebo_ver); mix(k.byte_off); mix((uint64_t(k.count) << 32) | k.idx_type);
            return static_cast<size_t>(h);
        }
    };
    struct ConvertedVbKey {
        uint32_t primary_vbo = 0;
        uint64_t primary_ver = 0;
        uint64_t primary_ptr = 0;
        uint32_t vert_count = 0;
        uint32_t active_mask = 0;
        uint64_t layout_sig = 0;
        bool operator==(const ConvertedVbKey& o) const = default;
    };
    struct ConvertedVbHash {
        size_t operator()(const ConvertedVbKey& k) const noexcept {
            uint64_t h = 14695981039346656037ULL;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ULL; };
            mix(k.primary_vbo); mix(k.primary_ver); mix(k.primary_ptr);
            mix((uint64_t(k.vert_count) << 32) | k.active_mask); mix(k.layout_sig);
            return static_cast<size_t>(h);
        }
    };
    struct ConvertedVbEntry {
        uint32_t chunk_idx = UINT32_MAX;
        D3D12_GPU_VIRTUAL_ADDRESS gpu_va = 0;
        uint32_t stride_bytes = 0;
        uint32_t vert_count = 0;
    };

    ID3D12PipelineState* cached_pso = nullptr;
    PSOKey last_pso_key{};
    bool last_pso_key_valid = false;
    D3D12_PRIMITIVE_TOPOLOGY cached_topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    D3D12_VIEWPORT cached_vp{};
    bool cached_vp_valid = false;
    D3D12_RECT cached_scissor{};
    bool cached_scissor_valid = false;
    uint32_t cached_stencil_ref = 0;
    bool cached_stencil_valid = false;
    uint64_t cached_srv_gpu_ptr = 0;
    uint64_t cached_sampler_gpu_ptr = 0;
    D3D12_GPU_VIRTUAL_ADDRESS cached_ib_va = 0;
    uint32_t cached_ib_size = 0;
    DXGI_FORMAT cached_ib_fmt = DXGI_FORMAT_UNKNOWN;
    D3D12_VERTEX_BUFFER_VIEW cached_vbvs[8]{};
    UINT cached_vb_count = 0;
    uint32_t cached_cb_prog_id = 0;
    uint64_t cached_cb_ver = 0;
    uint32_t cached_cb_size = 0;
    D3D12_GPU_VIRTUAL_ADDRESS cached_cb_addr = 0;
    D3D12_GPU_VIRTUAL_ADDRESS cached_bound_cb_addr = 0;
    bool cached_grade_dirty = true;
    uint32_t draw_sto_mask = 0;   // pc_color_grade.w for the next draw: bit i = t<i> stochastic, bit 2 = sharpened weights
    uint32_t cached_sto_mask = 0;
    uint64_t frame_seq = 1;
    uint32_t next_srv_gen = 1;
    uint32_t cached_prog_id = 0;
    const D3D12ProgramEntry* cached_prog_entry = nullptr;
    uint32_t persistent_srv_cursor = 0;
    bool need_persistent_srv_gc = false;
    std::unordered_map<SrvTableKey, uint32_t, SrvTableKeyHash> srv_table_cache;
    struct FastSrv2Entry {
        uint64_t key = 0;
        uint32_t sampler_table = 0;
        uint32_t dst_slot = 0;
        bool valid = false;
    };
    static constexpr size_t kSrv2CacheSize = 1024;
    std::array<FastSrv2Entry, kSrv2CacheSize> srv2_cache{};
    std::vector<StaticVramChunk> static_vram_chunks;
    size_t static_vram_total_bytes = 0;
    std::deque<RetiredStaticRange> retired_static_ranges;
    uint64_t static_vram_releases = 1; // grows whenever ranges come back
    size_t static_vram_used_bytes = 0;
    size_t static_vram_peak_bytes = 0;
    uint64_t static_vram_reclaimed_bytes = 0;
    uint64_t static_vram_refusals = 0;
    uint64_t static_chunk_copy_dest_mask = 0;
    bool static_chunk_over64_dirty = false;
    std::vector<RawGpuBufEntry> raw_gpu_bufs;
    std::vector<D3D12TextureEntry*> tex_ptrs;
    std::vector<D3D12ProgramEntry*> prog_ptrs;
    std::unordered_map<EboBoundsKey, uint64_t, EboBoundsHash> ebo_bounds_cache;
    std::unordered_map<ConvertedVbKey, ConvertedVbEntry, ConvertedVbHash> converted_vb_cache;

    // Video playback overlay state
    static constexpr uint32_t kVideoOverlayTexId = 0xFFFFFFFEu;
    bool video_overlay_active = false;
    uint32_t video_width = 0;
    uint32_t video_height = 0;
    bool loading_bar_active = false;
    float loading_bar_progress = 0.0f;
    float last_clear_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    uint32_t diag_present_seq = 0;
    uint32_t diag_frame_draws = 0;
    ComPtr<ID3D12PipelineState> video_pso;

    // PS2 Post-Processing Pipeline state (SLUS_214.23 Radiosity + BlurRGB Color Filter + Frame-History Trails)
    ComPtr<ID3D12Resource> ps2_scene_copy_tex;
    ComPtr<ID3D12Resource> ps2_radiosity_tex;
    ComPtr<ID3D12Resource> ps2_history_tex;
    ComPtr<ID3D12DescriptorHeap> ps2_rtv_heap;
    ComPtr<ID3D12PipelineState> ps2_radiosity_pso;
    ComPtr<ID3D12PipelineState> ps2_composite_pso;
    // Pause menu backdrop blur (apply_menu_blur): scene copy -> quarter size -> back, mixed by amount
    ComPtr<ID3D12PipelineState> menu_blur_down_pso;
    ComPtr<ID3D12PipelineState> menu_blur_up_pso;
    // Pre-HUD screen-space rain droplets (VCS Xbox Rain Droplets refraction shader)
    ComPtr<ID3D12PipelineState> rain_droplet_pso;
    std::mutex rain_droplets_mtx;
    std::vector<float> rain_droplets_7f;
    bool rain_droplets_drawn_this_frame = false;
    // Thumbnail capture (capture_d3d12_thumbnail): readback of one frame, serviced in begin_d3d12_frame
    ComPtr<ID3D12Resource> thumb_rb;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT thumb_fp{};
    UINT64 thumb_bytes = 0;
    uint32_t thumb_src_w = 0, thumb_src_h = 0, thumb_out_w = 0, thumb_out_h = 0;
    uint64_t thumb_fence = 0;   // 0: recorded this frame, not yet signalled
    bool thumb_pending = false;
    std::function<void(std::vector<uint8_t>&&, uint32_t, uint32_t)> thumb_done;
    std::function<void()> pre_overlay_hook;
    uint32_t ps2_scene_copy_srv_slot = 0;
    uint32_t ps2_radiosity_srv_slot = 0;
    uint32_t ps2_history_srv_slot = 0;
    uint32_t ps2_tex_width = 0;
    uint32_t ps2_tex_height = 0;
    bool ps2_history_valid = false;
    DWORD main_thread_id = 0;
    std::string screenshot_path;

    // TMP_STUTTER_AUDIT counters (reset each begin_d3d12_frame)
    bool tmp_audit_enabled = false;
    bool tmp_audit_checked = false;
    uint64_t tmp_frame_start_ns = 0;
    uint64_t tmp_wait_ns = 0;
    uint64_t tmp_pso_ns = 0;
    uint64_t tmp_vscomp_ns = 0;   // of tmp_pso_ns: HLSL compiles of vertex shader variants
    uint32_t tmp_pso_cnt = 0;
    uint64_t tmp_tex_ns = 0;
    uint32_t tmp_tex_cnt = 0;
    uint64_t tmp_buf_del_ns = 0;
    uint32_t tmp_buf_del_cnt = 0;
    uint64_t tmp_buf_up_ns = 0;
    uint64_t tmp_buf_up_bytes = 0;
    uint64_t tmp_texwait_ns = 0;     // draws waiting for a texture decode still in flight
    uint32_t tmp_texwait_cnt = 0;
    uint64_t tmp_texrec_ns = 0;      // texture uploads recorded by a draw (before the flush)
    uint32_t tmp_texrec_cnt = 0;
    uint32_t tmp_vram_fail = 0;
    uint32_t tmp_split_cnt = 0;
    uint32_t tmp_draws = 0;
    uint64_t tmp_pres_ns = 0;
    uint64_t tmp_draw_ns = 0;
    uint64_t tmp_ps2_ns = 0;
    uint64_t tmp_exec_ns = 0;
    uint64_t tmp_sum_frames = 0;
    double tmp_sum_wall = 0.0, tmp_sum_wait = 0.0, tmp_sum_pres = 0.0;
    double tmp_sum_pso = 0.0, tmp_sum_tex = 0.0, tmp_sum_buf = 0.0, tmp_sum_bdel = 0.0;
};

struct TmpScopedNsTimer {
    uint64_t* dst = nullptr;
    std::chrono::steady_clock::time_point t0{};
    TmpScopedNsTimer(bool en, uint64_t* out)
        : dst(en ? out : nullptr), t0(en ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
    ~TmpScopedNsTimer() {
        if (dst) {
            *dst += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        }
    }
};

D3D12State g_d3d;

// GL texture names tagged for stochastic sampling (lcs_stochastic.cpp). Written by the game's
// upload thread, read per draw: relaxed atomics, names past the table are never tagged.
constexpr uint32_t kStochasticIdLimit = 1u << 20;
std::atomic<uint8_t> g_stochastic_ids[kStochasticIdLimit];
std::atomic<int> g_stochastic_mode{0};
// Sampler set for mipmapped textures (0 = trilinear, n = anisotropic 2^n x; set_d3d12_anisotropy)
std::atomic<uint32_t> g_aniso_sampler_set{0};

void log_hresult_failure(const char* stage, HRESULT hr) {
    std::cerr << "[D3D12] " << stage << " failed (HRESULT=0x"
              << std::hex << static_cast<uint32_t>(hr) << std::dec << ").\n";
}

// The GPU stopped answering (driver crash or update, overclock, reset). Nothing can be drawn any more: say so
// and close the game the normal way, so that the settings are saved (main tells the player why).
void check_device(const char* stage, HRESULT hr) {
    if (SUCCEEDED(hr) || g_d3d.device_lost || !g_d3d.device) return;
    const HRESULT reason = g_d3d.device->GetDeviceRemovedReason();
    if (SUCCEEDED(reason)) return; // the call failed for another reason; the device is fine
    g_d3d.device_lost = true;
    log_hresult_failure(stage, hr);
    std::cerr << "[D3D12] The GPU stopped responding (device removed, reason 0x" << std::hex << static_cast<uint32_t>(reason)
              << std::dec << "). Closing the game.\n" << std::flush;
    if (g_d3d.window) PostMessageW(g_d3d.window, WM_CLOSE, 0, 0);
}

D3D12_CPU_DESCRIPTOR_HANDLE cpu_srv_handle(uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_d3d.cpu_srv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(slot) * g_d3d.srv_descriptor_size;
    return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE dsv_handle(uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_d3d.dsv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(slot) * g_d3d.dsv_descriptor_size;
    return h;
}

uint32_t active_target_width() {
    return (g_d3d.bound_fbo != 0 && g_d3d.fbo_width > 0) ? g_d3d.fbo_width : g_d3d.width;
}

uint32_t active_target_height() {
    return (g_d3d.bound_fbo != 0 && g_d3d.fbo_height > 0) ? g_d3d.fbo_height : g_d3d.height;
}

// Frame buffer 0: the scene's own target until it is resolved, then the back buffer.
D3D12_CPU_DESCRIPTOR_HANDLE current_rtv() {
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_d3d.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(g_d3d.scene_open ? kFrameCount : g_d3d.frame_index) * g_d3d.rtv_descriptor_size;
    return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE current_dsv() { return dsv_handle(g_d3d.scene_open ? kSceneDsvSlot : 0); }

void apply_current_render_targets() {
    if (g_d3d.bound_fbo != 0 && g_d3d.fbo_depth_tex_id != 0) {
        auto it = g_d3d.textures.find(g_d3d.fbo_depth_tex_id);
        if (it != g_d3d.textures.end() && it->second.is_depth && it->second.dsv_slot != 0) {
            D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsv_handle(it->second.dsv_slot);
            g_d3d.command_list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
            return;
        }
    }
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = current_rtv();
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = current_dsv();
    g_d3d.command_list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
}

// The viewport and the scissor are kept in window pixels; the scene's own target scales them.
bool draws_to_scene() { return g_d3d.scene_open && g_d3d.bound_fbo == 0; }

// Where the game draws in the scene's target, without the upscaler's sub-pixel offset: left, top, width, height.
std::array<float, 4> scaled_viewport(const D3D12_VIEWPORT& vp) {
    if (!draws_to_scene()) return {vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height};
    return {vp.TopLeftX * g_d3d.scene_scale_x, vp.TopLeftY * g_d3d.scene_scale_y, vp.Width * g_d3d.scene_scale_x, vp.Height * g_d3d.scene_scale_y};
}

void emit_viewport(const D3D12_VIEWPORT& vp) {
    const std::array<float, 4> at = scaled_viewport(vp);
    // (less than half a pixel: the centres of the pixels at the edges stay inside)
    const fsr::Jitter jitter = draws_to_scene() ? g_d3d.scene_jitter : fsr::Jitter{};
    const D3D12_VIEWPORT scaled{at[0] + jitter.x, at[1] + jitter.y, at[2], at[3], vp.MinDepth, vp.MaxDepth};
    g_d3d.command_list->RSSetViewports(1, &scaled);
    g_d3d.cached_vp = vp;
    g_d3d.cached_vp_valid = true;
}

void emit_scissor(const D3D12_RECT& r) {
    const float sx = draws_to_scene() ? g_d3d.scene_scale_x : 1.0f, sy = draws_to_scene() ? g_d3d.scene_scale_y : 1.0f;
    const auto low = [](LONG v, float s) { return static_cast<LONG>(std::floor(static_cast<float>(v) * s)); };
    const auto high = [](LONG v, float s) { return static_cast<LONG>(std::ceil(static_cast<float>(v) * s)); };
    const D3D12_RECT scaled{low(r.left, sx), low(r.top, sy), high(r.right, sx), high(r.bottom, sy)};
    g_d3d.command_list->RSSetScissorRects(1, &scaled);
    g_d3d.cached_scissor = r;
    g_d3d.cached_scissor_valid = true;
}

D3D12_CPU_DESCRIPTOR_HANDLE gpu_srv_cpu_handle(uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_d3d.gpu_srv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(slot) * g_d3d.srv_descriptor_size;
    return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE gpu_srv_gpu_handle(uint32_t slot) {
    D3D12_GPU_DESCRIPTOR_HANDLE h = g_d3d.gpu_srv_heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(slot) * g_d3d.srv_descriptor_size;
    return h;
}

struct UploadAllocation {
    uint8_t* cpu_ptr = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_addr = 0;
    size_t buffer_offset = 0;
};

bool alloc_upload_slice(size_t size, size_t alignment, UploadAllocation& out) {
    if (!g_d3d.upload_ring_mapped || size > kUploadBytesPerFrame) return false;
    size_t base = static_cast<size_t>(g_d3d.frame_index) * kUploadBytesPerFrame;
    size_t aligned = (g_d3d.upload_cursors[g_d3d.frame_index] + alignment - 1) & ~(alignment - 1);
    if (aligned + size + 4096u > kUploadBytesPerFrame) {
        return false;
    }
    g_d3d.upload_cursors[g_d3d.frame_index] = aligned + size;
    out.buffer_offset = base + aligned;
    out.cpu_ptr = g_d3d.upload_ring_mapped + out.buffer_offset;
    out.gpu_addr = g_d3d.upload_ring->GetGPUVirtualAddress() + out.buffer_offset;
    return true;
}

void reset_draw_state_cache(bool clear_srv_cache) {
    g_d3d.cached_pso = nullptr;
    g_d3d.last_pso_key_valid = false;
    g_d3d.cached_topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    g_d3d.cached_vp_valid = false;
    g_d3d.cached_scissor_valid = false;
    g_d3d.cached_stencil_valid = false;
    g_d3d.cached_srv_gpu_ptr = 0;
    g_d3d.cached_sampler_gpu_ptr = 0;
    g_d3d.cached_ib_va = 0;
    g_d3d.cached_ib_size = 0;
    g_d3d.cached_ib_fmt = DXGI_FORMAT_UNKNOWN;
    g_d3d.cached_vb_count = 0;
    g_d3d.cached_cb_prog_id = 0;
    g_d3d.cached_cb_ver = 0;
    g_d3d.cached_cb_size = 0;
    g_d3d.cached_cb_addr = 0;
    g_d3d.cached_bound_cb_addr = 0;
    g_d3d.cached_prog_id = 0;
    g_d3d.cached_prog_entry = nullptr;
    g_d3d.cached_grade_dirty = true;
    if (clear_srv_cache) {
        g_d3d.srv_table_cache.clear();
        g_d3d.srv2_cache.fill({});
        g_d3d.persistent_srv_cursor = 0;
    }
}

void split_command_list_and_wait() {
    if (!g_d3d.initialized || !g_d3d.frame_recording) return;
    ++g_d3d.tmp_split_cnt;
    std::cerr << "  [D3D12] WARN: split_command_list_and_wait! upload="
              << g_d3d.upload_cursors[g_d3d.frame_index]
              << "/" << kUploadBytesPerFrame
              << " srv=" << g_d3d.srv_cursors[g_d3d.frame_index]
              << "/" << kSrvPerFrame << "\n" << std::flush;

    HRESULT hr = g_d3d.command_list->Close();
    if (SUCCEEDED(hr)) {
        ID3D12CommandList* lists[] = {g_d3d.command_list.Get()};
        g_d3d.command_queue->ExecuteCommandLists(1, lists);
    }

    // Inline fence wait (avoids forward declaration ordering of wait_for_gpu)
    const uint64_t signal_val = g_d3d.next_fence_value++;
    if (SUCCEEDED(g_d3d.command_queue->Signal(g_d3d.fence.Get(), signal_val))) {
        if (g_d3d.fence->GetCompletedValue() < signal_val) {
            g_d3d.fence->SetEventOnCompletion(signal_val, g_d3d.fence_event.handle);
            WaitForSingleObject(g_d3d.fence_event.handle, INFINITE);
        }
    }
    for (uint32_t i = 0; i < kFrameCount; i++) {
        g_d3d.fence_values[i] = signal_val;
    }

    g_d3d.upload_cursors[g_d3d.frame_index] = 0;
    g_d3d.srv_cursors[g_d3d.frame_index] = 0;
    ++g_d3d.frame_seq;

    auto& alloc = g_d3d.command_allocators[g_d3d.frame_index];
    alloc->Reset();
    g_d3d.command_list->Reset(alloc.Get(), nullptr);

    apply_current_render_targets();

    ID3D12DescriptorHeap* heaps[] = {g_d3d.gpu_srv_heap.Get(), g_d3d.sampler_heap.Get()};
    g_d3d.command_list->SetDescriptorHeaps(2, heaps);
    g_d3d.command_list->SetGraphicsRootSignature(g_d3d.root_signature.Get());
    reset_draw_state_cache(false);
    emit_viewport(g_d3d.current_viewport);
    emit_scissor(g_d3d.current_scissor);
}

bool alloc_frame_upload(size_t size, size_t alignment, UploadAllocation& out) {
    if (alloc_upload_slice(size, alignment, out)) return true;
    if (g_d3d.frame_recording && size <= kUploadBytesPerFrame) {
        split_command_list_and_wait();
        return alloc_upload_slice(size, alignment, out);
    }
    return false;
}

std::vector<uint8_t> unpack_pixels_to_rgba8(uint32_t width, uint32_t height,
                                            uint32_t format, uint32_t type,
                                            const void* pixels) {
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> rgba(count * 4, 255);
    if (!pixels || count == 0) return rgba;

    const uint8_t* src8 = static_cast<const uint8_t*>(pixels);
    const uint16_t* src16 = static_cast<const uint16_t*>(pixels);

    if (type == 0x8033) {
        // GL_UNSIGNED_SHORT_4_4_4_4
        for (size_t i = 0; i < count; i++) {
            uint16_t p = src16[i];
            rgba[i * 4 + 0] = static_cast<uint8_t>(((p >> 12) & 0xF) * 17);
            rgba[i * 4 + 1] = static_cast<uint8_t>(((p >> 8) & 0xF) * 17);
            rgba[i * 4 + 2] = static_cast<uint8_t>(((p >> 4) & 0xF) * 17);
            rgba[i * 4 + 3] = static_cast<uint8_t>((p & 0xF) * 17);
        }
    } else if (type == 0x8034) {
        // GL_UNSIGNED_SHORT_5_5_5_1
        for (size_t i = 0; i < count; i++) {
            uint16_t p = src16[i];
            rgba[i * 4 + 0] = static_cast<uint8_t>((((p >> 11) & 0x1F) * 255 + 15) / 31);
            rgba[i * 4 + 1] = static_cast<uint8_t>((((p >> 6) & 0x1F) * 255 + 15) / 31);
            rgba[i * 4 + 2] = static_cast<uint8_t>((((p >> 1) & 0x1F) * 255 + 15) / 31);
            rgba[i * 4 + 3] = (p & 1) ? 255 : 0;
        }
    } else if (type == 0x8363) {
        // GL_UNSIGNED_SHORT_5_6_5
        for (size_t i = 0; i < count; i++) {
            uint16_t p = src16[i];
            rgba[i * 4 + 0] = static_cast<uint8_t>((((p >> 11) & 0x1F) * 255 + 15) / 31);
            rgba[i * 4 + 1] = static_cast<uint8_t>((((p >> 5) & 0x3F) * 255 + 31) / 63);
            rgba[i * 4 + 2] = static_cast<uint8_t>(((p & 0x1F) * 255 + 15) / 31);
            rgba[i * 4 + 3] = 255;
        }
    } else if (format == 0x1908) {
        // GL_RGBA + GL_UNSIGNED_BYTE
        std::memcpy(rgba.data(), src8, count * 4);
    } else if (format == 0x80E1) {
        // GL_BGRA_EXT (Android/mobile BGRA buffers)
        for (size_t i = 0; i < count; i++) {
            rgba[i * 4 + 0] = src8[i * 4 + 2];
            rgba[i * 4 + 1] = src8[i * 4 + 1];
            rgba[i * 4 + 2] = src8[i * 4 + 0];
            rgba[i * 4 + 3] = src8[i * 4 + 3];
        }
    } else if (format == 0x1907) {
        // GL_RGB
        for (size_t i = 0; i < count; i++) {
            rgba[i * 4 + 0] = src8[i * 3 + 0];
            rgba[i * 4 + 1] = src8[i * 3 + 1];
            rgba[i * 4 + 2] = src8[i * 3 + 2];
            rgba[i * 4 + 3] = 255;
        }
    } else if (format == 0x190A) {
        // GL_LUMINANCE_ALPHA
        for (size_t i = 0; i < count; i++) {
            uint8_t l = src8[i * 2 + 0];
            uint8_t a = src8[i * 2 + 1];
            rgba[i * 4 + 0] = l;
            rgba[i * 4 + 1] = l;
            rgba[i * 4 + 2] = l;
            rgba[i * 4 + 3] = a;
        }
    } else if (format == 0x1909) {
        // GL_LUMINANCE
        for (size_t i = 0; i < count; i++) {
            uint8_t l = src8[i];
            rgba[i * 4 + 0] = l;
            rgba[i * 4 + 1] = l;
            rgba[i * 4 + 2] = l;
            rgba[i * 4 + 3] = 255;
        }
    } else if (format == 0x1906) {
        // GL_ALPHA (expand to white RGBA so alpha masks tint geometry instead of blacking it out)
        for (size_t i = 0; i < count; i++) {
            rgba[i * 4 + 0] = 255;
            rgba[i * 4 + 1] = 255;
            rgba[i * 4 + 2] = 255;
            rgba[i * 4 + 3] = src8[i];
        }
    }
    return rgba;
}

// Recycled RGBA8 Texture2D resources keyed by size and mip count. Creating a committed
// resource costs ~0.8 ms; streaming keeps retiring and requesting the same handful of sizes.
// Accessed from the render thread and from texture pipeline workers (ID3D12Device is
// free-threaded).
struct ColorTexturePool {
    std::mutex mtx;
    std::unordered_map<uint64_t, std::vector<std::pair<ComPtr<ID3D12Resource>, bool>>> free;
    size_t bytes = 0;
    size_t budget = 256ull * 1024ull * 1024ull;
};
ColorTexturePool g_tex_pool;

// How the pool did (printed at shutdown): textures taken from it, created, and dropped past its budget
struct TexturePoolCounters {
    std::atomic<uint64_t> reused{0}, created{0}, create_ns{0}, dropped{0};
};
TexturePoolCounters g_tex_pool_counters;

// Color textures live in 64 MB heaps (CreatePlacedResource) instead of an allocation each: a committed texture
// took ~0.7 ms to create, the kernel allocation (creating it unzeroed changed nothing), 37% of a texture
// pipeline job, and the benchmark tour creates ~8200. Each heap keeps a free list (offset -> size, merged on
// free). Textures of 64 KB or less take 4 KB-aligned blocks where the driver allows it. A texture's block is
// written in the texture itself (private data), so a texture released some other way only leaves its block
// unused, never handed out twice. Thread-safe (texture pipeline workers). LCS_TEX_PLACED=0: committed (A/B).
class TextureHeaps {
public:
    // A texture placed in one of the heaps, or nullptr (the caller then creates a committed one).
    ComPtr<ID3D12Resource> create(ID3D12Device* device, D3D12_RESOURCE_DESC desc) {
        if (!m_enabled || !device) return nullptr;
        desc.Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
        D3D12_RESOURCE_ALLOCATION_INFO info = device->GetResourceAllocationInfo(0, 1, &desc);
        if (info.Alignment != D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT) {
            desc.Alignment = 0;
            info = device->GetResourceAllocationInfo(0, 1, &desc);
        }
        if (info.SizeInBytes == 0 || info.SizeInBytes > kHeapBytes / 2 || info.Alignment == 0 ||
            info.Alignment > D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT) {
            return nullptr;
        }
        std::lock_guard<std::mutex> lk(m_mutex);
        Placement p{0, m_generation, 0, info.SizeInBytes};
        bool found = false;
        for (size_t i = 0; i < m_heaps.size() && !found; ++i) {
            if (allocate(m_heaps[i], info.SizeInBytes, info.Alignment, p.offset)) {
                p.heap = static_cast<uint32_t>(i);
                found = true;
            }
        }
        if (!found) {
            D3D12_HEAP_DESC hd{};
            hd.SizeInBytes = kHeapBytes;
            hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
            hd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
            hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
            Heap heap;
            if (FAILED(device->CreateHeap(&hd, IID_PPV_ARGS(&heap.heap)))) return nullptr;
            heap.free[0] = kHeapBytes;
            m_heaps.push_back(std::move(heap));
            p.heap = static_cast<uint32_t>(m_heaps.size() - 1);
            if (!allocate(m_heaps.back(), info.SizeInBytes, info.Alignment, p.offset)) return nullptr;
        }
        ComPtr<ID3D12Resource> res;
        if (FAILED(device->CreatePlacedResource(m_heaps[p.heap].heap.Get(), p.offset, &desc,
                                                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&res))) ||
            FAILED(res->SetPrivateData(kPlacementGuid, sizeof(p), &p))) {
            res.Reset();
            free_block(m_heaps[p.heap], p.offset, p.size);
            return nullptr;
        }
        ++m_placed;
        return res;
    }

    // Lets go of a texture the GPU no longer uses; its block goes back to its heap when it was the last reference.
    void release(ComPtr<ID3D12Resource> res) {
        if (!res) return;
        Placement p{};
        UINT size = sizeof(p);
        const bool placed = SUCCEEDED(res->GetPrivateData(kPlacementGuid, &size, &p)) && size == sizeof(p);
        std::lock_guard<std::mutex> lk(m_mutex);
        if (res.Reset() != 0 || !placed || p.generation != m_generation || p.heap >= m_heaps.size()) return;
        free_block(m_heaps[p.heap], p.offset, p.size);
    }

    // At shutdown, once every texture is gone
    void clear() {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (!m_heaps.empty()) {
            std::cout << "[D3D12] Texture heaps: " << m_heaps.size() << " x " << (kHeapBytes >> 20) << " MB, "
                      << m_placed << " textures placed\n" << std::flush;
        }
        m_heaps.clear();
        m_placed = 0;
        ++m_generation;
    }

private:
    static constexpr uint64_t kHeapBytes = 64ull << 20;
    // {6C1D7A52-3B9E-4C1F-9A51-2E7D40B3186F}: where a placed texture sits
    static constexpr GUID kPlacementGuid = {0x6c1d7a52, 0x3b9e, 0x4c1f, {0x9a, 0x51, 0x2e, 0x7d, 0x40, 0xb3, 0x18, 0x6f}};
    struct Placement {
        uint32_t heap;
        uint32_t generation;
        uint64_t offset;
        uint64_t size;
    };
    struct Heap {
        ComPtr<ID3D12Heap> heap;
        std::map<uint64_t, uint64_t> free;  // offset -> size
    };

    // First fit
    static bool allocate(Heap& h, uint64_t size, uint64_t align, uint64_t& offset) {
        for (auto it = h.free.begin(); it != h.free.end(); ++it) {
            const uint64_t start = it->first;
            const uint64_t end = start + it->second;
            const uint64_t at = (start + align - 1) & ~(align - 1);
            if (at + size > end) continue;
            h.free.erase(it);
            if (at > start) h.free[start] = at - start;
            if (at + size < end) h.free[at + size] = end - (at + size);
            offset = at;
            return true;
        }
        return false;
    }

    static void free_block(Heap& h, uint64_t offset, uint64_t size) {
        auto next = h.free.lower_bound(offset);
        if (next != h.free.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second == offset) {
                offset = prev->first;
                size += prev->second;
                h.free.erase(prev);
            }
        }
        if (next != h.free.end() && offset + size == next->first) {
            size += next->second;
            h.free.erase(next);
        }
        h.free[offset] = size;
    }

    std::mutex m_mutex;
    std::vector<Heap> m_heaps;
    uint32_t m_generation = 1;
    uint64_t m_placed = 0;
    const bool m_enabled = [] {
        const char* e = std::getenv("LCS_TEX_PLACED");
        return !(e && *e == '0');
    }();
};
TextureHeaps g_tex_heaps;

inline uint64_t color_pool_key(uint32_t w, uint32_t h, uint32_t mips) {
    return (uint64_t(w) << 32) | (uint64_t(mips) << 24) | h;
}

bool is_poolable_color_texture(ID3D12Resource* res) {
    if (!res) return false;
    const D3D12_RESOURCE_DESC d = res->GetDesc();
    return d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.Format == DXGI_FORMAT_R8G8B8A8_UNORM &&
           d.DepthOrArraySize == 1 && d.SampleDesc.Count == 1 &&
           d.Flags == D3D12_RESOURCE_FLAG_NONE;
}

// Takes a pooled texture of this size and mip count or creates one. Thread-safe.
ComPtr<ID3D12Resource> acquire_color_texture(uint32_t w, uint32_t h, uint32_t mips, bool& in_srv_state) {
    mips = std::max(1u, mips);
    {
        std::lock_guard<std::mutex> lk(g_tex_pool.mtx);
        auto it = g_tex_pool.free.find(color_pool_key(w, h, mips));
        if (it != g_tex_pool.free.end() && !it->second.empty()) {
            auto entry = std::move(it->second.back());
            it->second.pop_back();
            g_tex_pool.bytes -= lcs::graphics::mip_chain_bytes(w, h, mips);
            in_srv_state = entry.second;
            g_tex_pool_counters.reused.fetch_add(1, std::memory_order_relaxed);
            return std::move(entry.first);
        }
    }
    ComPtr<ID3D12Resource> res;
    ID3D12Device* device = g_d3d.device.Get();
    if (!device) return res;
    const auto tc0 = std::chrono::steady_clock::now();
    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = w;
    desc.Height = h;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = static_cast<UINT16>(mips);
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    res = g_tex_heaps.create(device, desc);
    if (!res && FAILED(device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &desc,
                                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&res)))) {
        res.Reset();
    }
    g_tex_pool_counters.created.fetch_add(1, std::memory_order_relaxed);
    g_tex_pool_counters.create_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - tc0).count()), std::memory_order_relaxed);
    in_srv_state = false;
    return res;
}

// Returns a texture the GPU no longer uses to the pool (or drops it past the budget). Thread-safe.
void release_color_texture(ComPtr<ID3D12Resource> res, bool in_srv_state) {
    if (!res) return;
    const D3D12_RESOURCE_DESC d = res->GetDesc();
    const uint32_t w = static_cast<uint32_t>(d.Width);
    const size_t sz = lcs::graphics::mip_chain_bytes(w, d.Height, d.MipLevels);
    {
        std::lock_guard<std::mutex> lk(g_tex_pool.mtx);
        if (g_tex_pool.bytes + sz <= g_tex_pool.budget) {
            g_tex_pool.bytes += sz;
            g_tex_pool.free[color_pool_key(w, d.Height, d.MipLevels)].emplace_back(std::move(res), in_srv_state);
            return;
        }
    }
    g_tex_pool_counters.dropped.fetch_add(1, std::memory_order_relaxed);
    g_tex_heaps.release(std::move(res));
}

void* pipeline_acquire_resource(uint32_t w, uint32_t h, uint32_t mips, bool& in_srv_state) {
    return acquire_color_texture(w, h, mips, in_srv_state).Detach();
}

void pipeline_release_resource(void* res, bool in_srv_state) {
    ComPtr<ID3D12Resource> owned;
    owned.Attach(static_cast<ID3D12Resource*>(res));
    release_color_texture(std::move(owned), in_srv_state);
}

// Background releaser for fence-completed D3D12 resources & retired color textures.
// Keeps bulk COM Release() / heap frees (e.g. 7000+ resources on island switches) off the render thread.
struct RetiredFrameResources {
    std::vector<ComPtr<ID3D12Resource>> resources;
    std::vector<std::pair<ComPtr<ID3D12Resource>, bool>> color_textures;
};

void release_retired_frame(RetiredFrameResources&& batch) {
    batch.resources.clear();
    for (auto& [res, in_srv] : batch.color_textures) {
        release_color_texture(std::move(res), in_srv);
    }
    batch.color_textures.clear();
}

std::atomic<bool> g_async_vram_releaser_active{false};

lcs::graphics::AsyncResourceReleaser<RetiredFrameResources>& async_vram_releaser() {
    static lcs::graphics::AsyncResourceReleaser<RetiredFrameResources> s_releaser(
        [](RetiredFrameResources&& batch) { release_retired_frame(std::move(batch)); });
    g_async_vram_releaser_active.store(true, std::memory_order_release);
    return s_releaser;
}

// Retires a texture resource on the current frame slot: plain color textures go back to
// the pool after the fence, everything else is released.
void retire_texture_resource(D3D12TextureEntry& tex) {
    if (!tex.resource) return;
    if (!tex.is_depth && is_poolable_color_texture(tex.resource.Get())) {
        g_d3d.retired_color_textures[g_d3d.frame_index].emplace_back(std::move(tex.resource), tex.in_srv_state);
    } else {
        g_d3d.retired_resources[g_d3d.frame_index].push_back(std::move(tex.resource));
    }
    tex.resource.Reset();
}

bool record_texture_upload(uint32_t tex_id, D3D12TextureEntry& tex) {
    if (!tex.pending_upload || !tex.resource || !g_d3d.frame_recording) return !tex.pending_upload;
    uint32_t w = tex.full_upload ? tex.width : tex.sub_w;
    uint32_t h = tex.full_upload ? tex.height : tex.sub_h;
    const std::vector<uint8_t>* src_vec = !tex.rgba_staging.empty() ? &tex.rgba_staging : tex.rgba_shared.get();
    const uint8_t* src_pixels = src_vec ? src_vec->data() : nullptr;
    if (w == 0 || h == 0 || !src_pixels) {
        tex.pending_upload = false;
        std::vector<uint8_t>().swap(tex.rgba_staging);
        tex.rgba_shared.reset();
        return true;
    }

    // Full uploads carry the whole mip chain (packed level after level); a sub-rectangle only
    // touches level 0. Each level gets its own placed footprint in the upload ring.
    struct LevelCopy {
        size_t ring_offset;
        size_t src_offset;
        uint32_t w, h, pitch;
    };
    std::array<LevelCopy, 16> levels{};
    uint32_t level_count = tex.full_upload ? std::clamp(tex.mip_levels, 1u, 16u) : 1u;
    if (level_count > 1 && src_vec->size() < lcs::graphics::mip_chain_bytes(w, h, level_count)) level_count = 1;
    size_t total_upload = 0;
    size_t src_offset = 0;
    for (uint32_t l = 0, lw = w, lh = h; l < level_count; ++l) {
        const uint32_t pitch = (lw * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
                               ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
        total_upload = (total_upload + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) &
                       ~size_t(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
        levels[l] = {total_upload, src_offset, lw, lh, pitch};
        total_upload += size_t(pitch) * lh;
        src_offset += size_t(lw) * lh * 4u;
        lw = std::max(1u, lw >> 1);
        lh = std::max(1u, lh >> 1);
    }

    UploadAllocation alloc;
    if (!alloc_frame_upload(total_upload, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, alloc)) {
        return false;
    }

    for (uint32_t l = 0; l < level_count; ++l) {
        const LevelCopy& lc = levels[l];
        const uint32_t row_bytes = lc.w * 4u;
        uint8_t* dst = alloc.cpu_ptr + lc.ring_offset;
        const uint8_t* src = src_pixels + lc.src_offset;
        if (lc.pitch == row_bytes) {
            std::memcpy(dst, src, static_cast<size_t>(row_bytes) * lc.h);
        } else {
            for (uint32_t y = 0; y < lc.h; y++) {
                std::memcpy(dst + static_cast<size_t>(y) * lc.pitch, src + static_cast<size_t>(y) * row_bytes, row_bytes);
            }
        }
    }

    if (tex.in_srv_state) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = tex.resource.Get();
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_d3d.command_list->ResourceBarrier(1, &b);
    }

    const UINT dst_x = tex.full_upload ? 0 : static_cast<UINT>(std::max(0, tex.sub_x));
    const UINT dst_y = tex.full_upload ? 0 : static_cast<UINT>(std::max(0, tex.sub_y));
    for (uint32_t l = 0; l < level_count; ++l) {
        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = tex.resource.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = l;

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = g_d3d.upload_ring.Get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint.Offset = alloc.buffer_offset + levels[l].ring_offset;
        src_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        src_loc.PlacedFootprint.Footprint.Width = levels[l].w;
        src_loc.PlacedFootprint.Footprint.Height = levels[l].h;
        src_loc.PlacedFootprint.Footprint.Depth = 1;
        src_loc.PlacedFootprint.Footprint.RowPitch = levels[l].pitch;
        g_d3d.command_list->CopyTextureRegion(&dst_loc, l == 0 ? dst_x : 0, l == 0 ? dst_y : 0, 0, &src_loc, nullptr);
    }

    D3D12_RESOURCE_BARRIER b_done{};
    b_done.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b_done.Transition.pResource = tex.resource.Get();
    b_done.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b_done.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    b_done.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    g_d3d.command_list->ResourceBarrier(1, &b_done);

    tex.in_srv_state = true;
    tex.pending_upload = false;
    std::vector<uint8_t>().swap(tex.rgba_staging);
    tex.rgba_shared.reset();
    (void)tex_id;
    return true;
}

// Gives the entry a CPU SRV slot if it has none. Returns false when the heap is full.
bool ensure_cpu_srv_slot(D3D12TextureEntry& tex) {
    if (tex.cpu_slot != 0) return true;
    if (!g_d3d.free_cpu_srv_slots.empty()) {
        tex.cpu_slot = g_d3d.free_cpu_srv_slots.back();
        g_d3d.free_cpu_srv_slots.pop_back();
        return true;
    }
    if (g_d3d.next_cpu_srv_slot >= kMaxCpuTextures) {
        static bool logged_full = false;
        if (!logged_full) {
            logged_full = true;
            std::cerr << "[D3D12] CPU SRV heap full (" << kMaxCpuTextures << " slots).\n";
        }
        return false;
    }
    tex.cpu_slot = g_d3d.next_cpu_srv_slot++;
    return true;
}

// (Re)creates the RGBA8 SRV for the entry's current resource and bumps its generation so
// cached descriptor tables referencing the old resource are not reused.
void create_texture_srv(D3D12TextureEntry& tex) {
    if (!tex.resource || !ensure_cpu_srv_slot(tex)) return;
    D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv_desc.Texture2D.MipLevels = std::max(1u, tex.mip_levels);
    g_d3d.device->CreateShaderResourceView(tex.resource.Get(), &srv_desc, cpu_srv_handle(tex.cpu_slot));
    tex.srv_gen = ++g_d3d.next_srv_gen;
    if (tex.srv_gen == 0) tex.srv_gen = ++g_d3d.next_srv_gen;
}

// Moves a finished TextureJob's pixels (and pre-made GPU resource) into the texture entry
// and queues its upload. The job must be done.
void attach_async_texture(uint32_t tex_id, D3D12TextureEntry& tex) {
    std::shared_ptr<lcs::graphics::TextureJob> job = std::move(tex.async_job);
    tex.async_job.reset();
    if (!job || !job->ok || !job->rgba) return;

    const uint32_t mips = std::max(1u, job->mip_levels);
    const bool size_changed = (tex.width != job->width || tex.height != job->height ||
                               tex.mip_levels != mips || tex.is_depth);
    if (job->gpu_resource || size_changed || !tex.resource) {
        retire_texture_resource(tex);
        tex.width = job->width;
        tex.height = job->height;
        tex.mip_levels = mips;
        tex.is_depth = false;
        tex.in_dsv_state = false;
        if (job->gpu_resource) {
            tex.resource.Attach(static_cast<ID3D12Resource*>(job->gpu_resource));
            tex.in_srv_state = job->gpu_in_srv_state;
            job->gpu_resource = nullptr;
        } else {
            tex.resource = acquire_color_texture(tex.width, tex.height, tex.mip_levels, tex.in_srv_state);
            if (!tex.resource) return;
        }
        create_texture_srv(tex);
    }
    std::vector<uint8_t>().swap(tex.rgba_staging);
    tex.rgba_shared = job->rgba;
    tex.full_upload = true;
    if (!tex.pending_upload) {
        tex.pending_upload = true;
        g_d3d.pending_texture_uploads.push_back(tex_id);
    }
}

// Attaches every texture whose decode finished; called at each upload flush.
void poll_async_textures() {
    if (g_d3d.async_textures.empty()) return;
    size_t keep = 0;
    for (size_t i = 0; i < g_d3d.async_textures.size(); ++i) {
        const uint32_t tid = g_d3d.async_textures[i];
        auto it = g_d3d.textures.find(tid);
        if (it == g_d3d.textures.end() || !it->second.async_job) continue;
        if (it->second.async_job->done()) {
            attach_async_texture(tid, it->second);
        } else {
            g_d3d.async_textures[keep++] = tid;
        }
    }
    g_d3d.async_textures.resize(keep);
}

// A draw needs this texture now: finish its decode on this thread if necessary and
// record any pending upload, so the draw never samples a texture without its contents
// (or a recycled resource still holding another texture's pixels).
void prepare_texture_for_draw(uint32_t tex_id, D3D12TextureEntry& tex) {
    if (tex.async_job) {
        const bool audit = g_d3d.tmp_audit_enabled && !tex.async_job->done();
        const auto tw0 = audit ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        lcs::graphics::TexturePipeline::instance().complete(*tex.async_job);
        if (audit) {
            const uint64_t ns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - tw0).count());
            g_d3d.tmp_texwait_ns += ns;
            ++g_d3d.tmp_texwait_cnt;
            if (ns > 2000000u) {
                const auto& j = *tex.async_job;
                std::cout << "  [TMP_D3D] texwait " << (static_cast<double>(ns) / 1e6) << " ms fmt=0x" << std::hex
                          << j.internal_format << std::dec << " " << j.width << "x" << j.height
                          << (j.want_mips ? " mips" : "") << "\n";
            }
        }
        attach_async_texture(tex_id, tex);
    }
    if (tex.pending_upload && g_d3d.frame_recording) {
        TmpScopedNsTimer rec_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_texrec_ns);
        if (g_d3d.tmp_audit_enabled) ++g_d3d.tmp_texrec_cnt;
        record_texture_upload(tex_id, tex);
    }
}

void flush_pending_texture_uploads() {
    poll_async_textures();
    if (g_d3d.pending_texture_uploads.empty() || !g_d3d.frame_recording) return;
    const auto tp0 = g_d3d.tmp_audit_enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    std::vector<uint32_t> remaining;
    for (uint32_t tid : g_d3d.pending_texture_uploads) {
        auto it = g_d3d.textures.find(tid);
        if (it != g_d3d.textures.end()) {
            if (!record_texture_upload(tid, it->second)) {
                remaining.push_back(tid);
            } else {
                ++g_d3d.tmp_tex_cnt;
            }
        }
    }
    g_d3d.pending_texture_uploads.swap(remaining);
    if (g_d3d.tmp_audit_enabled) {
        g_d3d.tmp_tex_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - tp0).count());
    }
}

// Transition chunk state between COPY_DEST and GENERIC_READ only on state change
void transition_static_chunk(D3D12State::StaticVramChunk& ch, D3D12_RESOURCE_STATES target) {
    if (ch.state == target) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = ch.resource.Get();
    b.Transition.StateBefore = ch.state;
    b.Transition.StateAfter = target;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    g_d3d.command_list->ResourceBarrier(1, &b);
    ch.state = target;
}

// Gives a buffer's part of the pool back. The frame being recorded, or the last one submitted, may still read
// it: next_fence_value is signalled after both.
void retire_static_range(uint32_t chunk_idx, D3D12_GPU_VIRTUAL_ADDRESS va, size_t bytes) {
    if (va == 0 || bytes == 0 || chunk_idx >= g_d3d.static_vram_chunks.size()) return;
    const size_t offset = static_cast<size_t>(va - g_d3d.static_vram_chunks[chunk_idx].gpu_base);
    g_d3d.retired_static_ranges.push_back({g_d3d.next_fence_value, chunk_idx, offset, bytes});
}

void reclaim_static_ranges() {
    if (g_d3d.retired_static_ranges.empty()) return;
    const uint64_t done = g_d3d.fence->GetCompletedValue();
    bool any = false;
    while (!g_d3d.retired_static_ranges.empty() && g_d3d.retired_static_ranges.front().fence_value <= done) {
        const auto& r = g_d3d.retired_static_ranges.front();
        g_d3d.static_vram_chunks[r.chunk_idx].ranges.release(r.offset, r.bytes);
        g_d3d.static_vram_used_bytes -= r.bytes;
        g_d3d.static_vram_reclaimed_bytes += r.bytes;
        g_d3d.retired_static_ranges.pop_front();
        any = true;
    }
    if (any) ++g_d3d.static_vram_releases;
}

bool upload_to_static_vram_pool(const void* data, size_t bytes, size_t alignment,
                                uint32_t& out_chunk_idx, D3D12_GPU_VIRTUAL_ADDRESS& out_gpu_va) {
    if (!data || bytes == 0 || !g_d3d.frame_recording) return false;
    if (alignment > RangeAllocator::kGranularity) return false;
    if (bytes > kStaticVramChunkBytes || bytes > kUploadBytesPerFrame) return false;

    uint32_t chosen = UINT32_MAX;
    size_t aligned_off = 0;
    for (uint32_t ci = 0; ci < static_cast<uint32_t>(g_d3d.static_vram_chunks.size()); ++ci) {
        auto& ch = g_d3d.static_vram_chunks[ci];
        const size_t off = ch.ranges.allocate(bytes);
        if (off != RangeAllocator::kNone) {
            chosen = ci;
            aligned_off = off;
            break;
        }
    }
    if (chosen == UINT32_MAX) {
        if (g_d3d.static_vram_total_bytes + kStaticVramChunkBytes > kStaticVramMaxBytes) {
            ++g_d3d.tmp_vram_fail;
            ++g_d3d.static_vram_refusals;
            return false;
        }
        D3D12State::StaticVramChunk ch;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = kStaticVramChunkBytes;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_d3d.device->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr, IID_PPV_ARGS(&ch.resource)))) {
            return false;
        }
        ch.gpu_base = ch.resource->GetGPUVirtualAddress();
        ch.state = D3D12_RESOURCE_STATE_COPY_DEST;
        g_d3d.static_vram_total_bytes += kStaticVramChunkBytes;
        aligned_off = ch.ranges.allocate(bytes);
        chosen = static_cast<uint32_t>(g_d3d.static_vram_chunks.size());
        g_d3d.static_vram_chunks.push_back(std::move(ch));
    }

    UploadAllocation stage{};
    if (!alloc_frame_upload(bytes, 16, stage)) {
        g_d3d.static_vram_chunks[chosen].ranges.release(aligned_off, bytes);
        return false;
    }
    {
        TmpScopedNsTimer up_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_buf_up_ns);
        std::memcpy(stage.cpu_ptr, data, bytes);
        g_d3d.tmp_buf_up_bytes += bytes;
    }

    auto& ch = g_d3d.static_vram_chunks[chosen];
    transition_static_chunk(ch, D3D12_RESOURCE_STATE_COPY_DEST);
    g_d3d.command_list->CopyBufferRegion(
        ch.resource.Get(), aligned_off,
        g_d3d.upload_ring.Get(), stage.buffer_offset, bytes);
    g_d3d.static_vram_used_bytes += bytes;
    g_d3d.static_vram_peak_bytes = std::max(g_d3d.static_vram_peak_bytes, g_d3d.static_vram_used_bytes);
    if (chosen < 64u) g_d3d.static_chunk_copy_dest_mask |= (1ULL << chosen);
    else g_d3d.static_chunk_over64_dirty = true;
    out_chunk_idx = chosen;
    out_gpu_va = ch.gpu_base + aligned_off;
    return true;
}

DXGI_FORMAT map_gl_attrib_to_dxgi(uint32_t size, uint32_t type, uint8_t normalized) {
    switch (type) {
        case 0x1406: // GL_FLOAT
            if (size == 1) return DXGI_FORMAT_R32_FLOAT;
            if (size == 2) return DXGI_FORMAT_R32G32_FLOAT;
            if (size == 3) return DXGI_FORMAT_R32G32B32_FLOAT;
            if (size == 4) return DXGI_FORMAT_R32G32B32A32_FLOAT;
            return DXGI_FORMAT_UNKNOWN;
        case 0x140B: // GL_HALF_FLOAT
        case 0x8D61: // GL_HALF_FLOAT_OES
            if (size == 2) return DXGI_FORMAT_R16G16_FLOAT;
            if (size == 4) return DXGI_FORMAT_R16G16B16A16_FLOAT;
            return DXGI_FORMAT_UNKNOWN;
        case 0x1401: // GL_UNSIGNED_BYTE
            if (normalized) return (size == 4) ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_UNKNOWN;
            if (size == 4) return DXGI_FORMAT_R8G8B8A8_UINT;
            if (size == 2) return DXGI_FORMAT_R8G8_UINT;
            if (size == 1) return DXGI_FORMAT_R8_UINT;
            return DXGI_FORMAT_UNKNOWN;
        case 0x1400: // GL_BYTE
            if (normalized) return (size == 4) ? DXGI_FORMAT_R8G8B8A8_SNORM : DXGI_FORMAT_UNKNOWN;
            if (size == 4) return DXGI_FORMAT_R8G8B8A8_SINT;
            if (size == 2) return DXGI_FORMAT_R8G8_SINT;
            if (size == 1) return DXGI_FORMAT_R8_SINT;
            return DXGI_FORMAT_UNKNOWN;
        case 0x1402: // GL_SHORT
            if (normalized) {
                if (size == 2) return DXGI_FORMAT_R16G16_SNORM;
                if (size == 4) return DXGI_FORMAT_R16G16B16A16_SNORM;
                return DXGI_FORMAT_UNKNOWN;
            }
            if (size == 1) return DXGI_FORMAT_R16_SINT;
            if (size == 2) return DXGI_FORMAT_R16G16_SINT;
            if (size == 4) return DXGI_FORMAT_R16G16B16A16_SINT;
            return DXGI_FORMAT_UNKNOWN;
        case 0x1403: // GL_UNSIGNED_SHORT
            if (normalized) {
                if (size == 2) return DXGI_FORMAT_R16G16_UNORM;
                if (size == 4) return DXGI_FORMAT_R16G16B16A16_UNORM;
                return DXGI_FORMAT_UNKNOWN;
            }
            if (size == 1) return DXGI_FORMAT_R16_UINT;
            if (size == 2) return DXGI_FORMAT_R16G16_UINT;
            if (size == 4) return DXGI_FORMAT_R16G16B16A16_UINT;
            return DXGI_FORMAT_UNKNOWN;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

uint32_t gl_attrib_natural_stride(uint32_t size, uint32_t type) {
    uint32_t bpc = 4;
    switch (type) {
        case 0x1400: case 0x1401: bpc = 1; break;
        case 0x1402: case 0x1403: case 0x140B: case 0x8D61: bpc = 2; break;
        default: bpc = 4; break;
    }
    return std::max(1u, std::min(size, 4u)) * bpc;
}

bool create_render_targets() {
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = g_d3d.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t i = 0; i < kFrameCount; i++) {
        HRESULT hr = g_d3d.swap_chain->GetBuffer(i, IID_PPV_ARGS(&g_d3d.render_targets[i]));
        if (FAILED(hr)) {
            log_hresult_failure("IDXGISwapChain3::GetBuffer", hr);
            return false;
        }
        g_d3d.device->CreateRenderTargetView(g_d3d.render_targets[i].Get(), nullptr, rtv_handle);
        rtv_handle.ptr += g_d3d.rtv_descriptor_size;
    }
    return true;
}

bool create_depth_stencil(uint32_t width, uint32_t height) {
    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = std::max(1u, width);
    desc.Height = std::max(1u, height);
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE clear_val{};
    clear_val.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    clear_val.DepthStencil.Depth = 1.0f;
    clear_val.DepthStencil.Stencil = 0;

    HRESULT hr = g_d3d.device->CreateCommittedResource(
        &heap_props,
        D3D12_HEAP_FLAG_NONE,
        &desc,
        D3D12_RESOURCE_STATE_DEPTH_WRITE,
        &clear_val,
        IID_PPV_ARGS(&g_d3d.depth_stencil)
    );
    if (FAILED(hr)) {
        log_hresult_failure("CreateCommittedResource (DepthStencil)", hr);
        return false;
    }

    D3D12_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
    dsv_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsv_desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    g_d3d.device->CreateDepthStencilView(
        g_d3d.depth_stencil.Get(),
        &dsv_desc,
        g_d3d.dsv_heap->GetCPUDescriptorHandleForHeapStart()
    );
    return true;
}

// Sampler descriptor heap: kSamplerSets sets of 9 tables of 8 samplers (3 AddressU x 3
// AddressV: WRAP, CLAMP, MIRROR). Set 0 is trilinear (tables 0..8, also used directly by the
// post-process and video passes); sets 1..4 are anisotropic 2x/4x/8x/16x for draws whose
// main texture is mipmapped (display.aniso). All sets stay fixed, so changing the option never
// rewrites descriptors the GPU may still be reading. The second half has them again with the mip
// bias of the upscaler's scene, written while the GPU is idle.
void write_samplers(bool upscaled_scene, float mip_bias) {
    static constexpr D3D12_TEXTURE_ADDRESS_MODE kAddrModes[3] = {
        D3D12_TEXTURE_ADDRESS_MODE_WRAP,
        D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        D3D12_TEXTURE_ADDRESS_MODE_MIRROR,
    };
    D3D12_CPU_DESCRIPTOR_HANDLE sampler_cpu = g_d3d.sampler_heap->GetCPUDescriptorHandleForHeapStart();
    if (upscaled_scene) sampler_cpu.ptr += static_cast<SIZE_T>(kSamplerHeapSize / 2) * g_d3d.sampler_descriptor_size;
    for (uint32_t set = 0; set < kSamplerSets; set++) {
        for (uint32_t u_mode = 0; u_mode < 3; u_mode++) {
            for (uint32_t v_mode = 0; v_mode < 3; v_mode++) {
                for (uint32_t slot = 0; slot < 8; slot++) {
                    D3D12_SAMPLER_DESC samp_desc{};
                    samp_desc.Filter = (set == 0) ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_ANISOTROPIC;
                    samp_desc.MaxAnisotropy = (set == 0) ? 1u : (1u << set);
                    samp_desc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
                    samp_desc.MaxLOD = D3D12_FLOAT32_MAX;
                    samp_desc.MipLODBias = mip_bias;
                    samp_desc.AddressU = kAddrModes[u_mode];
                    samp_desc.AddressV = kAddrModes[v_mode];
                    samp_desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;

                    g_d3d.device->CreateSampler(&samp_desc, sampler_cpu);
                    sampler_cpu.ptr += g_d3d.sampler_descriptor_size;
                }
            }
        }
    }
}

bool create_root_signature() {
    D3D12_DESCRIPTOR_RANGE srv_range{};
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = kMaxSamplers;
    srv_range.BaseShaderRegister = 0;
    srv_range.RegisterSpace = 0;
    srv_range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_DESCRIPTOR_RANGE sampler_range{};
    sampler_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    sampler_range.NumDescriptors = kMaxSamplers; // 8 samplers (s0..s7) per table
    sampler_range.BaseShaderRegister = 0;
    sampler_range.RegisterSpace = 0;
    sampler_range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].Descriptor.RegisterSpace = 0;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &srv_range;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1;
    params[2].DescriptorTable.pDescriptorRanges = &sampler_range;
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[3].Constants.ShaderRegister = 1;
    params[3].Constants.RegisterSpace = 0;
    params[3].Constants.Num32BitValues = 4;
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 4;
    desc.pParameters = params;
    desc.NumStaticSamplers = 0;
    desc.pStaticSamplers = nullptr;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ComPtr<ID3DBlob> sig_blob;
    ComPtr<ID3DBlob> err_blob;
    HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig_blob, &err_blob);
    if (FAILED(hr)) {
        if (err_blob) {
            std::cerr << "[D3D12] RootSig error: "
                      << static_cast<const char*>(err_blob->GetBufferPointer()) << "\n";
        }
        return false;
    }

    hr = g_d3d.device->CreateRootSignature(
        0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(),
        IID_PPV_ARGS(&g_d3d.root_signature));
    if (FAILED(hr)) {
        log_hresult_failure("CreateRootSignature", hr);
        return false;
    }

    write_samplers(false, 0.0f);
    write_samplers(true, 0.0f);
    return true;
}

void wait_for_gpu() {
    if (!g_d3d.command_queue || !g_d3d.fence || !g_d3d.fence_event.handle) return;

    const uint64_t signal_val = g_d3d.next_fence_value++;
    if (SUCCEEDED(g_d3d.command_queue->Signal(g_d3d.fence.Get(), signal_val))) {
        if (g_d3d.fence->GetCompletedValue() < signal_val) {
            g_d3d.fence->SetEventOnCompletion(signal_val, g_d3d.fence_event.handle);
            WaitForSingleObject(g_d3d.fence_event.handle, INFINITE);
        }
    }
    for (uint32_t i = 0; i < kFrameCount; i++) {
        g_d3d.fence_values[i] = signal_val;
    }
}

void wait_for_frame(uint32_t idx) {
    const uint64_t target = g_d3d.fence_values[idx];
    if (g_d3d.fence->GetCompletedValue() < target) {
        g_d3d.fence->SetEventOnCompletion(target, g_d3d.fence_event.handle);
        WaitForSingleObject(g_d3d.fence_event.handle, INFINITE);
    }
}

std::string narrow_adapter_name(const WCHAR* wide_name) {
    if (!wide_name) return "Unknown GPU";
    int len = WideCharToMultiByte(CP_UTF8, 0, wide_name, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return "Unknown GPU";
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide_name, -1, out.data(), len, nullptr, nullptr);
    return out;
}

D3D12_BLEND to_d3d12_blend(uint32_t gl_factor, bool is_alpha) {
    switch (gl_factor) {
        case 0:      return D3D12_BLEND_ZERO;
        case 1:      return D3D12_BLEND_ONE;
        case 0x0300: return is_alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
        case 0x0301: return is_alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
        case 0x0302: return D3D12_BLEND_SRC_ALPHA;
        case 0x0303: return D3D12_BLEND_INV_SRC_ALPHA;
        case 0x0304: return D3D12_BLEND_DEST_ALPHA;
        case 0x0305: return D3D12_BLEND_INV_DEST_ALPHA;
        case 0x0306: return is_alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
        case 0x0307: return is_alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
        case 0x0308: return D3D12_BLEND_SRC_ALPHA_SAT;
        default:     return D3D12_BLEND_ONE;
    }
}

D3D12_BLEND_OP to_d3d12_blend_op(uint32_t gl_eq) {
    switch (gl_eq) {
        case 0x800A: return D3D12_BLEND_OP_SUBTRACT;
        case 0x800B: return D3D12_BLEND_OP_REV_SUBTRACT;
        case 0x8006:
        default:     return D3D12_BLEND_OP_ADD;
    }
}

D3D12_COMPARISON_FUNC to_d3d12_cmp(uint32_t gl_func) {
    switch (gl_func) {
        case 0x0200: return D3D12_COMPARISON_FUNC_NEVER;
        case 0x0201: return D3D12_COMPARISON_FUNC_LESS;
        case 0x0202: return D3D12_COMPARISON_FUNC_EQUAL;
        case 0x0203: return D3D12_COMPARISON_FUNC_LESS_EQUAL;
        case 0x0204: return D3D12_COMPARISON_FUNC_GREATER;
        case 0x0205: return D3D12_COMPARISON_FUNC_NOT_EQUAL;
        case 0x0206: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
        case 0x0207: return D3D12_COMPARISON_FUNC_ALWAYS;
        default:     return D3D12_COMPARISON_FUNC_LESS;
    }
}

D3D12_STENCIL_OP to_d3d12_stencil_op(uint32_t gl_op) {
    switch (gl_op) {
        case 0x0000: return D3D12_STENCIL_OP_ZERO;
        case 0x1E00: return D3D12_STENCIL_OP_KEEP;
        case 0x1E01: return D3D12_STENCIL_OP_REPLACE;
        case 0x1E02: return D3D12_STENCIL_OP_INCR_SAT;
        case 0x1E03: return D3D12_STENCIL_OP_DECR_SAT;
        case 0x150A: return D3D12_STENCIL_OP_INVERT;
        case 0x8507: return D3D12_STENCIL_OP_INCR;
        case 0x8508: return D3D12_STENCIL_OP_DECR;
        default:     return D3D12_STENCIL_OP_KEEP;
    }
}

static inline bool is_dxgi_sint_format(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_R8_SINT || fmt == DXGI_FORMAT_R8G8_SINT || fmt == DXGI_FORMAT_R8G8B8A8_SINT ||
           fmt == DXGI_FORMAT_R16_SINT || fmt == DXGI_FORMAT_R16G16_SINT || fmt == DXGI_FORMAT_R16G16B16A16_SINT;
}

static inline bool is_dxgi_uint_format(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_R8_UINT || fmt == DXGI_FORMAT_R8G8_UINT || fmt == DXGI_FORMAT_R8G8B8A8_UINT ||
           fmt == DXGI_FORMAT_R16_UINT || fmt == DXGI_FORMAT_R16G16_UINT || fmt == DXGI_FORMAT_R16G16B16A16_UINT;
}

// Compiled shaders kept across sessions (build/shaders/dxbc_cache.bin). The game's GLSL is translated to HLSL
// and compiled with D3DCompile when a program or a vertex-shader variant is first needed: 4-16 ms each, which
// showed up as hitches whenever a new variant appeared in play (92% of the PSO creation time in the benchmark
// tour), and at every load. Keyed by the HLSL source, entry point, target and flags (two 64-bit hashes), so a
// change in the translator changes the key. Append-only records after an 8-byte magic:
// [key0 u64][key1 u64][size u32][check u64][size bytes]; a truncated or damaged record ends the load.
// LCS_SHADER_CACHE=0 turns it off.
class ShaderBlobCache {
public:
    // Same as D3DCompile(src, len, nullptr, nullptr, nullptr, entry, target, flags, 0, &out, &err)
    HRESULT compile(const char* src, size_t len, const char* entry, const char* target, UINT flags,
                    ComPtr<ID3DBlob>& out, ComPtr<ID3DBlob>& err) {
        uint64_t k0 = 0, k1 = 0;
        key_of(src, len, entry, target, flags, k0, k1);
        std::lock_guard<std::mutex> lk(m_mutex);
        if (enabled()) {
            auto it = m_blobs.find({k0, k1});
            if (it != m_blobs.end()) {
                out = it->second;
                ++m_hits;
                return S_OK;
            }
        }
        const auto t0 = std::chrono::steady_clock::now();
        const HRESULT hr = D3DCompile(src, len, nullptr, nullptr, nullptr, entry, target, flags, 0, &out, &err);
        m_compile_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        ++m_misses;
        if (SUCCEEDED(hr) && out && enabled()) {
            m_blobs[{k0, k1}] = out;
            append(k0, k1, out.Get());
        }
        return hr;
    }

    void print_stats() {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_hits + m_misses == 0) return;
        std::cout << "[ShaderCache] " << m_hits << " shaders from the cache, " << m_misses << " compiled ("
                  << (m_compile_ns / 1000000ULL) << " ms)\n" << std::flush;
    }

private:
    static constexpr char kMagic[8] = {'L', 'C', 'S', 'D', 'X', 'B', 'C', '1'};
    static constexpr size_t kMaxFileBytes = 64ull * 1024ull * 1024ull;

    static uint64_t fnv1a(uint64_t h, const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ULL;
        }
        return h;
    }
    static uint64_t mix64(uint64_t h, const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < n; ++i) {
            h = (h ^ p[i]) * 0x9E3779B97F4A7C15ULL;
            h ^= h >> 29;
        }
        return h;
    }
    static void key_of(const char* src, size_t len, const char* entry, const char* target, UINT flags,
                       uint64_t& k0, uint64_t& k1) {
        const uint64_t tail[2] = {static_cast<uint64_t>(len), static_cast<uint64_t>(flags)};
        k0 = fnv1a(14695981039346656037ULL, src, len);
        k0 = fnv1a(k0, entry, std::strlen(entry) + 1);
        k0 = fnv1a(k0, target, std::strlen(target) + 1);
        k0 = fnv1a(k0, tail, sizeof(tail));
        k1 = mix64(0xC2B2AE3D27D4EB4FULL, src, len);
        k1 = mix64(k1, entry, std::strlen(entry) + 1);
        k1 = mix64(k1, target, std::strlen(target) + 1);
        k1 = mix64(k1, tail, sizeof(tail));
    }

    bool enabled() {
        if (!m_loaded) load();
        return m_enabled;
    }

    void load() {
        m_loaded = true;
        if (const char* e = std::getenv("LCS_SHADER_CACHE"); e && *e == '0') return;
        m_enabled = true;
        std::error_code ec;
        const auto size = std::filesystem::file_size(m_path, ec);
        if (ec || size < sizeof(kMagic) || size > kMaxFileBytes) return;  // none yet (or too big: start over)
        std::ifstream in(m_path, std::ios::binary);
        std::vector<char> buf(static_cast<size_t>(size));
        if (!in.read(buf.data(), static_cast<std::streamsize>(buf.size())) ||
            std::memcmp(buf.data(), kMagic, sizeof(kMagic)) != 0) {
            return;
        }
        size_t pos = sizeof(kMagic);
        size_t good_end = pos;
        while (pos + 28u <= buf.size()) {
            uint64_t k0 = 0, k1 = 0, check = 0;
            uint32_t n = 0;
            std::memcpy(&k0, buf.data() + pos, 8);
            std::memcpy(&k1, buf.data() + pos + 8, 8);
            std::memcpy(&n, buf.data() + pos + 16, 4);
            std::memcpy(&check, buf.data() + pos + 20, 8);
            if (n == 0 || pos + 28u + n > buf.size()) break;
            const char* bytes = buf.data() + pos + 28u;
            if (mix64(0, bytes, n) != check) break;
            ComPtr<ID3DBlob> blob;
            if (FAILED(D3DCreateBlob(n, &blob)) || !blob) break;
            std::memcpy(blob->GetBufferPointer(), bytes, n);
            m_blobs[{k0, k1}] = std::move(blob);
            pos += 28u + n;
            good_end = pos;
        }
        m_file_end = good_end;  // records after a damaged one are written over
        std::cout << "[ShaderCache] " << m_blobs.size() << " compiled shaders loaded from " << m_path.string()
                  << "\n" << std::flush;
    }

    void append(uint64_t k0, uint64_t k1, ID3DBlob* blob) {
        if (m_write_failed) return;
        const uint32_t n = static_cast<uint32_t>(blob->GetBufferSize());
        if (m_file_end + 28u + n > kMaxFileBytes) return;
        std::error_code ec;
        std::filesystem::create_directories(m_path.parent_path(), ec);
        std::fstream f;
        if (m_file_end == 0) {
            f.open(m_path, std::ios::binary | std::ios::out | std::ios::trunc);
            if (f) f.write(kMagic, sizeof(kMagic));
            m_file_end = sizeof(kMagic);
        } else {
            f.open(m_path, std::ios::binary | std::ios::in | std::ios::out);
            if (f) f.seekp(static_cast<std::streamoff>(m_file_end));
        }
        const uint64_t check = mix64(0, blob->GetBufferPointer(), n);
        if (f) {
            f.write(reinterpret_cast<const char*>(&k0), 8);
            f.write(reinterpret_cast<const char*>(&k1), 8);
            f.write(reinterpret_cast<const char*>(&n), 4);
            f.write(reinterpret_cast<const char*>(&check), 8);
            f.write(static_cast<const char*>(blob->GetBufferPointer()), n);
        }
        if (!f) {
            m_write_failed = true;
            std::cerr << "[ShaderCache] Could not write " << m_path.string() << "\n";
            return;
        }
        m_file_end += 28u + n;
    }

    std::mutex m_mutex;
    const std::filesystem::path m_path = std::filesystem::path("build") / "shaders" / "dxbc_cache.bin";
    std::map<std::pair<uint64_t, uint64_t>, ComPtr<ID3DBlob>> m_blobs;
    bool m_loaded = false;
    bool m_enabled = false;
    bool m_write_failed = false;
    size_t m_file_end = 0;
    uint64_t m_hits = 0;
    uint64_t m_misses = 0;
    uint64_t m_compile_ns = 0;
};

ShaderBlobCache& shader_cache() {
    static ShaderBlobCache s_cache;
    return s_cache;
}

ID3D12PipelineState* get_or_create_pso(const PSOKey& key, const D3D12ProgramEntry& prog) {
    const size_t pso_slot = PSOKeyHash{}(key) & (D3D12State::kFastPsoCacheSize - 1);
    auto& fe = g_d3d.fast_pso_cache[pso_slot];
    if (fe.valid && fe.key == key) {
        return fe.pso;
    }
    auto it = g_d3d.pso_cache.find(key);
    if (it != g_d3d.pso_cache.end()) {
        ID3D12PipelineState* raw = it->second.Get();
        fe = {key, raw, true};
        return raw;
    }
    if (!prog.valid) return nullptr;
    const auto pso_t0 = g_d3d.tmp_audit_enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

    uint32_t sint_mask = 0;
    uint32_t uint_mask = 0;
    std::vector<D3D12_INPUT_ELEMENT_DESC> input_elems;
    for (size_t i = 0; i < prog.attribs.size(); i++) {
        D3D12_INPUT_ELEMENT_DESC elem{};
        elem.SemanticName = "ATTR";
        elem.SemanticIndex = static_cast<UINT>(prog.attribs[i].location);
        if (i < 8 && (key.attr_native_mask & (1u << i)) != 0 && key.attr_dxgi_formats[i] != 0) {
            const DXGI_FORMAT fmt = static_cast<DXGI_FORMAT>(key.attr_dxgi_formats[i]);
            elem.Format = fmt;
            elem.InputSlot = static_cast<UINT>(i);
            elem.AlignedByteOffset = 0;
            const int32_t loc = prog.attribs[i].location;
            if (loc >= 0 && loc < 16) {
                if (is_dxgi_sint_format(fmt)) sint_mask |= (1u << static_cast<uint32_t>(loc));
                else if (is_dxgi_uint_format(fmt)) uint_mask |= (1u << static_cast<uint32_t>(loc));
            }
        } else {
            elem.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            elem.InputSlot = 0;
            elem.AlignedByteOffset = static_cast<UINT>(i * 16);
        }
        elem.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        input_elems.push_back(elem);
    }

    ID3DBlob* vs_blob = prog.vs_bytecode.Get();
    const uint32_t mask_key = (sint_mask << 16) | (uint_mask & 0xFFFFu);
    if (mask_key != 0) {
        auto vit = prog.vs_variants.find(mask_key);
        if (vit != prog.vs_variants.end() && vit->second) {
            vs_blob = vit->second.Get();
        } else if (!prog.vs_preprocessed.empty()) {
            TranslatedProgramHLSL var_hlsl = translate_program_to_hlsl(
                prog.vs_preprocessed, prog.fs_preprocessed, prog.bound_attribs, sint_mask, uint_mask);
            ComPtr<ID3DBlob> new_vs;
            ComPtr<ID3DBlob> err_blob;
            const UINT compile_flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL2;
            TmpScopedNsTimer vscomp_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_vscomp_ns);
            HRESULT hr_vs = shader_cache().compile(var_hlsl.vs_hlsl.data(), var_hlsl.vs_hlsl.size(), "main", "vs_5_0",
                                                   compile_flags, new_vs, err_blob);
            if (FAILED(hr_vs) || !new_vs) {
                std::cerr << "[D3D12] VS variant compile failed for program " << key.prog_id
                          << " sint=0x" << std::hex << sint_mask << " uint=0x" << uint_mask << std::dec << ": "
                          << (err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "unknown") << "\n";
                return nullptr;
            }
            vs_blob = new_vs.Get();
            prog.vs_variants.emplace(mask_key, std::move(new_vs));
        }
    }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = g_d3d.root_signature.Get();
    pso_desc.VS = {vs_blob->GetBufferPointer(), vs_blob->GetBufferSize()};
    pso_desc.PS = {prog.ps_bytecode->GetBufferPointer(), prog.ps_bytecode->GetBufferSize()};
    pso_desc.InputLayout = {input_elems.data(), static_cast<UINT>(input_elems.size())};

    pso_desc.BlendState.AlphaToCoverageEnable = FALSE;
    pso_desc.BlendState.IndependentBlendEnable = FALSE;
    auto& rt0 = pso_desc.BlendState.RenderTarget[0];
    rt0.BlendEnable = key.blend_enabled ? TRUE : FALSE;
    rt0.SrcBlend = to_d3d12_blend(key.blend_src_rgb, false);
    rt0.DestBlend = to_d3d12_blend(key.blend_dst_rgb, false);
    rt0.BlendOp = to_d3d12_blend_op(key.blend_eq_rgb);
    rt0.SrcBlendAlpha = to_d3d12_blend(key.blend_src_alpha, true);
    rt0.DestBlendAlpha = to_d3d12_blend(key.blend_dst_alpha, true);
    rt0.BlendOpAlpha = to_d3d12_blend_op(key.blend_eq_alpha);
    rt0.RenderTargetWriteMask = (key.color_mask & 0xF);

    pso_desc.SampleMask = UINT_MAX;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    if (!key.cull_enabled || key.cull_mode == 0x0408) {
        pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    } else if (key.cull_mode == 0x0404) {
        pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_FRONT;
    } else {
        pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
    }
    pso_desc.RasterizerState.FrontCounterClockwise = (key.front_face == 0x0901) ? TRUE : FALSE;
    pso_desc.RasterizerState.DepthClipEnable = TRUE;

    pso_desc.DepthStencilState.DepthEnable = key.depth_test ? TRUE : FALSE;
    pso_desc.DepthStencilState.DepthWriteMask = key.depth_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    pso_desc.DepthStencilState.DepthFunc = to_d3d12_cmp(key.depth_func);
    pso_desc.DepthStencilState.StencilEnable = key.stencil_enable ? TRUE : FALSE;
    pso_desc.DepthStencilState.StencilReadMask = key.stencil_read_mask;
    pso_desc.DepthStencilState.StencilWriteMask = key.stencil_write_mask;
    pso_desc.DepthStencilState.FrontFace.StencilFailOp = to_d3d12_stencil_op(key.stencil_sfail);
    pso_desc.DepthStencilState.FrontFace.StencilDepthFailOp = to_d3d12_stencil_op(key.stencil_zfail);
    pso_desc.DepthStencilState.FrontFace.StencilPassOp = to_d3d12_stencil_op(key.stencil_zpass);
    pso_desc.DepthStencilState.FrontFace.StencilFunc = to_d3d12_cmp(key.stencil_func);
    pso_desc.DepthStencilState.BackFace = pso_desc.DepthStencilState.FrontFace;

    pso_desc.PrimitiveTopologyType = static_cast<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(key.topology_type);
    if (key.depth_only_fbo) {
        pso_desc.NumRenderTargets = 0;
        pso_desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
        pso_desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        pso_desc.RasterizerState.DepthBias = 150;
        pso_desc.RasterizerState.SlopeScaledDepthBias = 1.5f;
        pso_desc.RasterizerState.DepthBiasClamp = 0.01f;
        rt0.RenderTargetWriteMask = 0;
    } else {
        pso_desc.NumRenderTargets = 1;
        pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pso_desc.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
        if (key.polygon_offset_fill) {
            float factor = 0.0f;
            std::memcpy(&factor, &key.polygon_offset_factor_bits, sizeof(float));
            pso_desc.RasterizerState.DepthBias = key.polygon_offset_units;
            pso_desc.RasterizerState.SlopeScaledDepthBias = factor;
            pso_desc.RasterizerState.DepthBiasClamp = 0.0f;
        }
    }
    pso_desc.SampleDesc.Count = key.samples;

    ComPtr<ID3D12PipelineState> pso;
    HRESULT hr = g_d3d.device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pso));
    if (FAILED(hr)) {
        log_hresult_failure("CreateGraphicsPipelineState", hr);
        return nullptr;
    }
    ID3D12PipelineState* raw = pso.Get();
    g_d3d.pso_cache.emplace(key, std::move(pso));
    g_d3d.fast_pso_cache[PSOKeyHash{}(key) & (D3D12State::kFastPsoCacheSize - 1)] = {key, raw, true};
    if (g_d3d.tmp_audit_enabled) {
        ++g_d3d.tmp_pso_cnt;
        g_d3d.tmp_pso_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - pso_t0).count());
    }
    return raw;
}

void decode_vertex_attrib(const D3D12VertexAttrDraw& attr, uint32_t vertex_index, float out[4]) {
    out[0] = attr.default_val[0];
    out[1] = attr.default_val[1];
    out[2] = attr.default_val[2];
    out[3] = attr.default_val[3];

    if (!attr.base_ptr) return;

    int32_t comps = std::clamp(attr.size, 1, 4);
    size_t comp_bytes = 4;
    switch (attr.type) {
        case 0x1400: // GL_BYTE
        case 0x1401: // GL_UNSIGNED_BYTE
            comp_bytes = 1;
            break;
        case 0x1402: // GL_SHORT
        case 0x1403: // GL_UNSIGNED_SHORT
            comp_bytes = 2;
            break;
        case 0x1406: // GL_FLOAT
        default:
            comp_bytes = 4;
            break;
    }

    size_t eff_stride = (attr.stride > 0) ? static_cast<size_t>(attr.stride) : (comp_bytes * static_cast<size_t>(comps));
    size_t byte_off = static_cast<size_t>(vertex_index) * eff_stride;
    if (attr.available_bytes > 0 && byte_off + comp_bytes * static_cast<size_t>(comps) > attr.available_bytes) {
        return;
    }

    const uint8_t* p = static_cast<const uint8_t*>(attr.base_ptr) + byte_off;
    for (int32_t c = 0; c < comps; c++) {
        float val = 0.0f;
        switch (attr.type) {
            case 0x1400: { // GL_BYTE
                int8_t v = static_cast<int8_t>(p[c]);
                val = attr.normalized ? std::max(-1.0f, static_cast<float>(v) / 127.0f) : static_cast<float>(v);
                break;
            }
            case 0x1401: { // GL_UNSIGNED_BYTE
                uint8_t v = p[c];
                val = attr.normalized ? (static_cast<float>(v) / 255.0f) : static_cast<float>(v);
                break;
            }
            case 0x1402: { // GL_SHORT
                int16_t v = 0;
                std::memcpy(&v, p + c * 2, 2);
                val = attr.normalized ? std::max(-1.0f, static_cast<float>(v) / 32767.0f) : static_cast<float>(v);
                break;
            }
            case 0x1403: { // GL_UNSIGNED_SHORT
                uint16_t v = 0;
                std::memcpy(&v, p + c * 2, 2);
                val = attr.normalized ? (static_cast<float>(v) / 65535.0f) : static_cast<float>(v);
                break;
            }
            case 0x1406: // GL_FLOAT
            default: {
                std::memcpy(&val, p + c * 4, 4);
                break;
            }
        }
        out[c] = val;
    }
}

inline void fill_attrib_const(float* dst, uint32_t vert_count, size_t v_stride_floats, const float def[4]) {
    const float d0 = def[0], d1 = def[1], d2 = def[2], d3 = def[3];
    for (uint32_t v = 0; v < vert_count; ++v, dst += v_stride_floats) {
        dst[0] = d0;
        dst[1] = d1;
        dst[2] = d2;
        dst[3] = d3;
    }
}

void unpack_attrib_column(
    const D3D12VertexAttrDraw& attr,
    uint32_t vert_start,
    uint32_t vert_count,
    float* dst_base,
    size_t v_stride_floats) {
    if (vert_count == 0) return;
    if (!attr.base_ptr) {
        fill_attrib_const(dst_base, vert_count, v_stride_floats, attr.default_val);
        return;
    }

    const int32_t comps = std::clamp(attr.size, 1, 4);
    size_t comp_bytes = 4;
    switch (attr.type) {
        case 0x1400: // GL_BYTE
        case 0x1401: // GL_UNSIGNED_BYTE
            comp_bytes = 1;
            break;
        case 0x1402: // GL_SHORT
        case 0x1403: // GL_UNSIGNED_SHORT
            comp_bytes = 2;
            break;
        case 0x1406: // GL_FLOAT
        default:
            comp_bytes = 4;
            break;
    }

    const size_t eff_stride = (attr.stride > 0)
        ? static_cast<size_t>(attr.stride)
        : (comp_bytes * static_cast<size_t>(comps));
    const size_t last_end =
        (static_cast<size_t>(vert_start) + static_cast<size_t>(vert_count) - 1) * eff_stride +
        comp_bytes * static_cast<size_t>(comps);
    if (attr.available_bytes > 0 && last_end > attr.available_bytes) {
        for (uint32_t v = 0; v < vert_count; ++v) {
            decode_vertex_attrib(attr, vert_start + v, dst_base + static_cast<size_t>(v) * v_stride_floats);
        }
        return;
    }

    const uint8_t* p = static_cast<const uint8_t*>(attr.base_ptr) + static_cast<size_t>(vert_start) * eff_stride;
    float* dst = dst_base;
    const float d1 = attr.default_val[1];
    const float d2 = attr.default_val[2];
    const float d3 = attr.default_val[3];

    switch (attr.type) {
        case 0x1406: { // GL_FLOAT
            if (comps == 4) {
                for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                    std::memcpy(dst, p, 16);
                }
            } else if (comps == 3) {
                for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                    std::memcpy(dst, p, 12);
                    dst[3] = d3;
                }
            } else if (comps == 2) {
                for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                    std::memcpy(dst, p, 8);
                    dst[2] = d2;
                    dst[3] = d3;
                }
            } else {
                for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                    std::memcpy(dst, p, 4);
                    dst[1] = d1;
                    dst[2] = d2;
                    dst[3] = d3;
                }
            }
            break;
        }
        case 0x1401: { // GL_UNSIGNED_BYTE
            static const auto kU8Norm = []() {
                std::array<float, 256> lut{};
                for (int i = 0; i < 256; ++i) lut[i] = static_cast<float>(i) / 255.0f;
                return lut;
            }();
            if (attr.normalized) {
                if (comps == 4) {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        dst[0] = kU8Norm[p[0]];
                        dst[1] = kU8Norm[p[1]];
                        dst[2] = kU8Norm[p[2]];
                        dst[3] = kU8Norm[p[3]];
                    }
                } else if (comps == 3) {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        dst[0] = kU8Norm[p[0]];
                        dst[1] = kU8Norm[p[1]];
                        dst[2] = kU8Norm[p[2]];
                        dst[3] = d3;
                    }
                } else if (comps == 2) {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        dst[0] = kU8Norm[p[0]];
                        dst[1] = kU8Norm[p[1]];
                        dst[2] = d2;
                        dst[3] = d3;
                    }
                } else {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        dst[0] = kU8Norm[p[0]];
                        dst[1] = d1;
                        dst[2] = d2;
                        dst[3] = d3;
                    }
                }
            } else {
                for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                    dst[0] = static_cast<float>(p[0]);
                    dst[1] = (comps >= 2) ? static_cast<float>(p[1]) : d1;
                    dst[2] = (comps >= 3) ? static_cast<float>(p[2]) : d2;
                    dst[3] = (comps >= 4) ? static_cast<float>(p[3]) : d3;
                }
            }
            break;
        }
        case 0x1402: { // GL_SHORT
            if (attr.normalized) {
                constexpr float kInv32767 = 1.0f / 32767.0f;
                if (comps == 3) {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        const auto* sp = reinterpret_cast<const int16_t*>(p);
                        dst[0] = std::max(-1.0f, static_cast<float>(sp[0]) * kInv32767);
                        dst[1] = std::max(-1.0f, static_cast<float>(sp[1]) * kInv32767);
                        dst[2] = std::max(-1.0f, static_cast<float>(sp[2]) * kInv32767);
                        dst[3] = d3;
                    }
                } else if (comps == 2) {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        const auto* sp = reinterpret_cast<const int16_t*>(p);
                        dst[0] = std::max(-1.0f, static_cast<float>(sp[0]) * kInv32767);
                        dst[1] = std::max(-1.0f, static_cast<float>(sp[1]) * kInv32767);
                        dst[2] = d2;
                        dst[3] = d3;
                    }
                } else if (comps == 4) {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        const auto* sp = reinterpret_cast<const int16_t*>(p);
                        dst[0] = std::max(-1.0f, static_cast<float>(sp[0]) * kInv32767);
                        dst[1] = std::max(-1.0f, static_cast<float>(sp[1]) * kInv32767);
                        dst[2] = std::max(-1.0f, static_cast<float>(sp[2]) * kInv32767);
                        dst[3] = std::max(-1.0f, static_cast<float>(sp[3]) * kInv32767);
                    }
                } else {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        const auto* sp = reinterpret_cast<const int16_t*>(p);
                        dst[0] = std::max(-1.0f, static_cast<float>(sp[0]) * kInv32767);
                        dst[1] = d1;
                        dst[2] = d2;
                        dst[3] = d3;
                    }
                }
            } else {
                if (comps == 3) {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        const auto* sp = reinterpret_cast<const int16_t*>(p);
                        dst[0] = static_cast<float>(sp[0]);
                        dst[1] = static_cast<float>(sp[1]);
                        dst[2] = static_cast<float>(sp[2]);
                        dst[3] = d3;
                    }
                } else if (comps == 2) {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        const auto* sp = reinterpret_cast<const int16_t*>(p);
                        dst[0] = static_cast<float>(sp[0]);
                        dst[1] = static_cast<float>(sp[1]);
                        dst[2] = d2;
                        dst[3] = d3;
                    }
                } else {
                    for (uint32_t v = 0; v < vert_count; ++v, p += eff_stride, dst += v_stride_floats) {
                        const auto* sp = reinterpret_cast<const int16_t*>(p);
                        dst[0] = static_cast<float>(sp[0]);
                        dst[1] = (comps >= 2) ? static_cast<float>(sp[1]) : d1;
                        dst[2] = (comps >= 3) ? static_cast<float>(sp[2]) : d2;
                        dst[3] = (comps >= 4) ? static_cast<float>(sp[3]) : d3;
                    }
                }
            }
            break;
        }
        default: {
            for (uint32_t v = 0; v < vert_count; ++v) {
                decode_vertex_attrib(attr, vert_start + v, dst_base + static_cast<size_t>(v) * v_stride_floats);
            }
            break;
        }
    }
}

void create_fallback_white_texture() {
    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 1;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;

    D3D12TextureEntry& fb = g_d3d.textures[0];
    fb.cpu_slot = 0;
    fb.width = 1;
    fb.height = 1;
    HRESULT hr = g_d3d.device->CreateCommittedResource(
        &heap_props, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&fb.resource));
    if (SUCCEEDED(hr)) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv_desc.Texture2D.MipLevels = 1;
        g_d3d.device->CreateShaderResourceView(fb.resource.Get(), &srv_desc, cpu_srv_handle(0));
        fb.rgba_staging = {255, 255, 255, 255};
        fb.pending_upload = true;
        fb.full_upload = true;
        g_d3d.pending_texture_uploads.push_back(0);
    }
}

} // namespace

bool init_d3d12_device(void* native_window, uint32_t width, uint32_t height) {
    if (g_d3d.initialized) return true;
    HWND hwnd = static_cast<HWND>(native_window);
    g_d3d.window = hwnd;
    g_d3d.device_lost = false;
    if (!hwnd) {
        std::cerr << "[D3D12] Cannot initialize without a valid HWND.\n";
        return false;
    }

    g_d3d.width = std::max(1u, width);
    g_d3d.height = std::max(1u, height);

    UINT dxgi_flags = 0;
#if defined(_DEBUG)
    ComPtr<ID3D12Debug> debug_ctrl;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_ctrl)))) {
        debug_ctrl->EnableDebugLayer();
        dxgi_flags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif

    HRESULT hr = CreateDXGIFactory2(dxgi_flags, IID_PPV_ARGS(&g_d3d.factory));
    if (FAILED(hr)) {
        log_hresult_failure("CreateDXGIFactory2", hr);
        return false;
    }

    ComPtr<IDXGIAdapter1> chosen_adapter;
    std::string adapter_name;
    for (UINT idx = 0;
         g_d3d.factory->EnumAdapterByGpuPreference(
             idx, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&chosen_adapter)) != DXGI_ERROR_NOT_FOUND;
         ++idx) {
        DXGI_ADAPTER_DESC1 desc{};
        chosen_adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            chosen_adapter.Reset();
            continue;
        }
        if (SUCCEEDED(D3D12CreateDevice(chosen_adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) {
            adapter_name = narrow_adapter_name(desc.Description);
            break;
        }
        chosen_adapter.Reset();
    }

    if (!chosen_adapter) {
        ComPtr<IDXGIAdapter> warp_adapter;
        hr = g_d3d.factory->EnumWarpAdapter(IID_PPV_ARGS(&warp_adapter));
        if (SUCCEEDED(hr)) {
            warp_adapter.As(&chosen_adapter);
            adapter_name = "Microsoft Basic Render Driver (WARP)";
        }
    }

    hr = D3D12CreateDevice(chosen_adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&g_d3d.device));
    if (FAILED(hr)) {
        log_hresult_failure("D3D12CreateDevice", hr);
        return false;
    }

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = g_d3d.device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&g_d3d.command_queue));
    if (FAILED(hr)) {
        log_hresult_failure("CreateCommandQueue", hr);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 sc_desc{};
    sc_desc.BufferCount = kFrameCount;
    sc_desc.Width = g_d3d.width;
    sc_desc.Height = g_d3d.height;
    sc_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc_desc.SampleDesc.Count = 1;

    ComPtr<IDXGIFactory5> factory5;
    BOOL allow_tearing = FALSE;
    if (SUCCEEDED(g_d3d.factory.As(&factory5)) &&
        SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing, sizeof(allow_tearing)))) {
        g_d3d.tearing_supported = (allow_tearing == TRUE);
    }
    if (g_d3d.tearing_supported) {
        sc_desc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }
    sc_desc.Flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ComPtr<IDXGISwapChain1> sc1;
    hr = g_d3d.factory->CreateSwapChainForHwnd(
        g_d3d.command_queue.Get(), hwnd, &sc_desc, nullptr, nullptr, &sc1);
    if (FAILED(hr) && (sc_desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) {
        sc_desc.Flags &= ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        hr = g_d3d.factory->CreateSwapChainForHwnd(
            g_d3d.command_queue.Get(), hwnd, &sc_desc, nullptr, nullptr, &sc1);
    }
    if (FAILED(hr)) {
        log_hresult_failure("CreateSwapChainForHwnd", hr);
        return false;
    }

    g_d3d.factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    hr = sc1.As(&g_d3d.swap_chain);
    if (FAILED(hr)) {
        log_hresult_failure("SwapChain1 -> SwapChain3", hr);
        return false;
    }
    if (sc_desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
        // Match triple-buffered swapchain (kFrameCount = 3): allows 2 frames queued/pipelined
        // so V-Sync overlaps CPU draw recording with scanout instead of stalling 7-9ms before drawFn.
        if (SUCCEEDED(g_d3d.swap_chain->SetMaximumFrameLatency(2))) {
            g_d3d.frame_latency_waitable = g_d3d.swap_chain->GetFrameLatencyWaitableObject();
        }
    }
    g_d3d.frame_index = g_d3d.swap_chain->GetCurrentBackBufferIndex();

    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc{};
    rtv_heap_desc.NumDescriptors = kFrameCount + 3; // the last ones: the scene target's, then the upscaler's (d3d12_fsr.inl)
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hr = g_d3d.device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&g_d3d.rtv_heap));
    if (FAILED(hr)) {
        log_hresult_failure("CreateDescriptorHeap (RTV)", hr);
        return false;
    }
    g_d3d.rtv_descriptor_size = g_d3d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC dsv_heap_desc{};
    dsv_heap_desc.NumDescriptors = kMaxDsvDescriptors;
    dsv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    hr = g_d3d.device->CreateDescriptorHeap(&dsv_heap_desc, IID_PPV_ARGS(&g_d3d.dsv_heap));
    if (FAILED(hr)) {
        log_hresult_failure("CreateDescriptorHeap (DSV)", hr);
        return false;
    }
    g_d3d.dsv_descriptor_size = g_d3d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

    D3D12_DESCRIPTOR_HEAP_DESC cpu_srv_desc{};
    cpu_srv_desc.NumDescriptors = kMaxCpuTextures;
    cpu_srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    cpu_srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = g_d3d.device->CreateDescriptorHeap(&cpu_srv_desc, IID_PPV_ARGS(&g_d3d.cpu_srv_heap));
    if (FAILED(hr)) {
        log_hresult_failure("CreateDescriptorHeap (CPU SRV)", hr);
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC gpu_srv_desc{};
    gpu_srv_desc.NumDescriptors = kPersistentSrvSlots + kFrameCount * kSrvPerFrame;
    gpu_srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    gpu_srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = g_d3d.device->CreateDescriptorHeap(&gpu_srv_desc, IID_PPV_ARGS(&g_d3d.gpu_srv_heap));
    if (FAILED(hr)) {
        log_hresult_failure("CreateDescriptorHeap (GPU SRV)", hr);
        return false;
    }
    g_d3d.srv_descriptor_size = g_d3d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // Sampler descriptor heap (kSamplerSets sets x 9 tables x 8 samplers; see create_root_signature)
    D3D12_DESCRIPTOR_HEAP_DESC sampler_desc{};
    sampler_desc.NumDescriptors = kSamplerHeapSize;
    sampler_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    sampler_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = g_d3d.device->CreateDescriptorHeap(&sampler_desc, IID_PPV_ARGS(&g_d3d.sampler_heap));
    if (FAILED(hr)) {
        log_hresult_failure("CreateDescriptorHeap (Sampler)", hr);
        return false;
    }
    g_d3d.sampler_descriptor_size = g_d3d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);

    if (!create_render_targets() || !create_depth_stencil(g_d3d.width, g_d3d.height) || !create_root_signature()) {
        shutdown_d3d12();
        return false;
    }

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upload_desc{};
    upload_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload_desc.Width = kFrameCount * kUploadBytesPerFrame;
    upload_desc.Height = 1;
    upload_desc.DepthOrArraySize = 1;
    upload_desc.MipLevels = 1;
    upload_desc.SampleDesc.Count = 1;
    upload_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    hr = g_d3d.device->CreateCommittedResource(
        &upload_heap, D3D12_HEAP_FLAG_NONE, &upload_desc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&g_d3d.upload_ring));
    if (FAILED(hr)) {
        log_hresult_failure("CreateCommittedResource (UploadRing)", hr);
        shutdown_d3d12();
        return false;
    }
    hr = g_d3d.upload_ring->Map(0, nullptr, reinterpret_cast<void**>(&g_d3d.upload_ring_mapped));
    if (FAILED(hr)) {
        log_hresult_failure("UploadRing::Map", hr);
        shutdown_d3d12();
        return false;
    }

    for (uint32_t i = 0; i < kFrameCount; i++) {
        hr = g_d3d.device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_d3d.command_allocators[i]));
        if (FAILED(hr)) {
            log_hresult_failure("CreateCommandAllocator", hr);
            shutdown_d3d12();
            return false;
        }
    }

    hr = g_d3d.device->CreateCommandList(
        0, D3D12_COMMAND_LIST_TYPE_DIRECT,
        g_d3d.command_allocators[g_d3d.frame_index].Get(),
        nullptr,
        IID_PPV_ARGS(&g_d3d.command_list)
    );
    if (FAILED(hr)) {
        log_hresult_failure("CreateCommandList", hr);
        shutdown_d3d12();
        return false;
    }
    g_d3d.command_list->Close();

    hr = g_d3d.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_d3d.fence));
    if (FAILED(hr)) {
        log_hresult_failure("CreateFence", hr);
        shutdown_d3d12();
        return false;
    }
    g_d3d.fence_event.reset(CreateEventA(nullptr, FALSE, FALSE, nullptr));
    if (!g_d3d.fence_event.handle) {
        std::cerr << "[D3D12] Failed to create fence event.\n";
        shutdown_d3d12();
        return false;
    }

    create_fallback_white_texture();
    g_d3d.current_viewport = {0.0f, 0.0f, static_cast<float>(g_d3d.width), static_cast<float>(g_d3d.height), 0.0f, 1.0f};
    g_d3d.current_scissor = {0, 0, static_cast<LONG>(g_d3d.width), static_cast<LONG>(g_d3d.height)};
    g_d3d.next_fence_value = 1;
    g_d3d.fence_values.fill(0);
    g_d3d.main_thread_id = GetCurrentThreadId();
    g_d3d.initialized = true;
    lcs::graphics::TexturePipeline::instance().set_resource_hooks(pipeline_acquire_resource, pipeline_release_resource);
    lcs::ui_overlay::init_d3d12(native_window, g_d3d.device.Get(), g_d3d.command_queue.Get(), kFrameCount);

    std::cout << "[D3D12] Device initialized on adapter: " << adapter_name
              << " (" << g_d3d.width << "x" << g_d3d.height << ", " << kFrameCount << " buffers)\n";
    return true;
}

void resize_d3d12_swapchain(uint32_t width, uint32_t height) {
    if (!g_d3d.initialized || g_d3d.device_lost || width == 0 || height == 0) return;
    if (width == g_d3d.width && height == g_d3d.height) return;

    if (g_d3d.frame_recording) {
        g_d3d.command_list->Close();
        g_d3d.frame_recording = false;
    }

    wait_for_gpu();

    for (auto& rt : g_d3d.render_targets) rt.Reset();
    g_d3d.depth_stencil.Reset();

    UINT sc_flags = g_d3d.tearing_supported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (g_d3d.frame_latency_waitable != nullptr) {
        sc_flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    }
    HRESULT hr = g_d3d.swap_chain->ResizeBuffers(
        kFrameCount, width, height, DXGI_FORMAT_R8G8B8A8_UNORM, sc_flags);
    if (FAILED(hr)) {
        log_hresult_failure("IDXGISwapChain3::ResizeBuffers", hr);
        check_device("IDXGISwapChain3::ResizeBuffers", hr);
        return;
    }

    g_d3d.width = width;
    g_d3d.height = height;
    g_d3d.current_viewport = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    g_d3d.current_scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    g_d3d.frame_index = g_d3d.swap_chain->GetCurrentBackBufferIndex();

    create_render_targets();
    create_depth_stencil(width, height);
    std::cout << "[D3D12] Swapchain resized to " << width << "x" << height << "\n";
}

void set_d3d12_scene_quality(int msaa, int scale, int upscaler, int quality, float sharpness) {
    g_d3d.scene_requested = gfx::scene_quality_from_settings(msaa, scale, upscaler, quality);
    const gfx::SceneQuality fallback = gfx::scene_quality_from_settings(msaa, scale);
    if (fallback != g_d3d.scene_fallback && !g_d3d.scene.upscaler) g_d3d.scene_built_w = 0; // it is what is drawn: made again
    g_d3d.scene_fallback = fallback;
    g_d3d.upscaler_sharpness = sharpness;
}
void set_d3d12_content_rect(int32_t x, int32_t y, int32_t width, int32_t height) { g_d3d.content = {x, y, width, height}; }

static ComPtr<ID3D12Resource> create_scene_image(uint32_t width, uint32_t height, DXGI_FORMAT format, uint32_t samples,
                                                 D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = samples;
    desc.Flags = flags;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = format == DXGI_FORMAT_R24G8_TYPELESS ? DXGI_FORMAT_D24_UNORM_S8_UINT : format;
    if (flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) clear.DepthStencil = {1.0f, 0};
    else clear.Color[3] = 1.0f;
    ComPtr<ID3D12Resource> out;
    if (FAILED(g_d3d.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                                     flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
                                                         ? &clear : nullptr, IID_PPV_ARGS(&out)))) {
        return nullptr;
    }
    return out;
}

static gfx::SceneLimits scene_limits() {
    gfx::SceneLimits limits;
    limits.max_dimension = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    for (const uint32_t n : {2u, 4u, 8u}) {
        bool supported = true;
        for (const DXGI_FORMAT format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT}) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels{format, n, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0};
            supported = supported && SUCCEEDED(g_d3d.device->CheckFeatureSupport(
                D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels, sizeof(levels))) && levels.NumQualityLevels > 0;
        }
        if (supported) limits.sample_mask |= n;
    }
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(g_d3d.factory->EnumAdapterByLuid(g_d3d.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))) &&
        SUCCEEDED(adapter->GetDesc1(&desc))) {
        // The textures need the rest. Integrated graphics have little memory of their own and share the system's.
        limits.max_bytes = std::max<uint64_t>(desc.DedicatedVideoMemory, desc.SharedSystemMemory / 2) / 3;
    }
    return limits;
}

// A full-screen pass over the window's image, for a pixel shader written against b0 and t0.
static bool create_fullscreen_pso(const char* pixel_shader, const char* name, ComPtr<ID3D12PipelineState>& pso,
                                  DXGI_FORMAT target = DXGI_FORMAT_R8G8B8A8_UNORM) {
    if (pso) return true;
    static constexpr const char* kVS = R"(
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
    ComPtr<ID3DBlob> vs, ps, err;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    if (FAILED(D3DCompile(kVS, std::strlen(kVS), nullptr, nullptr, nullptr, "main", "vs_5_0", flags, 0, &vs, &err)) ||
        FAILED(D3DCompile(pixel_shader, std::strlen(pixel_shader), nullptr, nullptr, nullptr, "main",
                          "ps_5_0", flags, 0, &ps, &err))) {
        std::cerr << "[D3D12] " << name << " shader error: "
                  << (err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown") << "\n";
        return false;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = g_d3d.root_signature.Get();
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = target;
    desc.SampleDesc.Count = 1;
    return SUCCEEDED(g_d3d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso)));
}

} // namespace lcs::graphics::d3d12
#include "d3d12_fsr.inl"
namespace lcs::graphics::d3d12 {

static void retire_scene_targets() {
    for (ComPtr<ID3D12Resource>* res : {std::addressof(g_d3d.scene_color), std::addressof(g_d3d.scene_depth), std::addressof(g_d3d.scene_resolved)}) {
        if (*res) g_d3d.retired_resources[g_d3d.frame_index].push_back(std::move(*res));
        res->Reset();
    }
    retire_upscaler_targets();
    g_d3d.scene = {};
    g_d3d.scene_built_for = {};
}

static bool ensure_scene_downscale_pso() {
    return create_fullscreen_pso(gfx::kSceneDownscalePS, "Scene downscale", g_d3d.scene_downscale_pso);
}

// Between frames: makes the scene's own target as the settings ask, or as close as the graphics card can.
static void ensure_scene_targets() {
    if (g_d3d.scene_requested.direct()) {
        if (!g_d3d.scene_built_for.direct()) retire_scene_targets();
        return;
    }
    if (g_d3d.scene_built_for == g_d3d.scene_requested && g_d3d.scene_built_w == g_d3d.width && g_d3d.scene_built_h == g_d3d.height) {
        return; // also when it fell short of the request: tried once
    }
    retire_scene_targets();
    g_d3d.scene_built_for = g_d3d.scene_requested;
    g_d3d.scene_built_w = g_d3d.width;
    g_d3d.scene_built_h = g_d3d.height;

    if (g_d3d.scene_requested.upscaler) {
        if (create_upscaler_targets(g_d3d.scene_requested)) {
            g_d3d.scene = g_d3d.scene_requested;
            return;
        }
        retire_scene_targets();
        g_d3d.scene_built_for = g_d3d.scene_requested;
    }
    const gfx::SceneQuality requested = g_d3d.scene_requested.upscaler ? g_d3d.scene_fallback : g_d3d.scene_requested;
    gfx::SceneQuality q = gfx::fit_scene_quality(requested, g_d3d.width, g_d3d.height, scene_limits());
    if (q.scale > 1 && g_d3d.scene_srv_slot == 0) {
        if (!g_d3d.free_cpu_srv_slots.empty()) {
            g_d3d.scene_srv_slot = g_d3d.free_cpu_srv_slots.back();
            g_d3d.free_cpu_srv_slots.pop_back();
        } else if (g_d3d.next_cpu_srv_slot < kMaxCpuTextures) {
            g_d3d.scene_srv_slot = g_d3d.next_cpu_srv_slot++;
        }
    }
    if (q.scale > 1 && (g_d3d.scene_srv_slot == 0 || !ensure_scene_downscale_pso())) q.scale = 1;
    for (; !q.direct(); q = gfx::lower_scene_quality(q)) {
        const uint32_t w = g_d3d.width * q.scale, h = g_d3d.height * q.scale;
        g_d3d.scene_color = create_scene_image(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, q.samples,
                                               D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
        g_d3d.scene_depth = create_scene_image(w, h, DXGI_FORMAT_D24_UNORM_S8_UINT, q.samples,
                                               D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        const bool want_resolved = q.samples > 1 && q.scale > 1;
        g_d3d.scene_resolved = want_resolved
            ? create_scene_image(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
            : nullptr;
        if (g_d3d.scene_color && g_d3d.scene_depth && (!want_resolved || g_d3d.scene_resolved)) break;
        g_d3d.scene_color.Reset();
        g_d3d.scene_depth.Reset();
        g_d3d.scene_resolved.Reset();
    }
    g_d3d.scene = q;
    g_d3d.scene_scale_x = g_d3d.scene_scale_y = static_cast<float>(q.scale);
    if (!q.direct()) {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_d3d.rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += static_cast<SIZE_T>(kFrameCount) * g_d3d.rtv_descriptor_size;
        g_d3d.device->CreateRenderTargetView(g_d3d.scene_color.Get(), nullptr, rtv);
        g_d3d.device->CreateDepthStencilView(g_d3d.scene_depth.Get(), nullptr, dsv_handle(kSceneDsvSlot));
        if (q.scale > 1) {
            ID3D12Resource* sampled = g_d3d.scene_resolved ? g_d3d.scene_resolved.Get() : g_d3d.scene_color.Get();
            g_d3d.device->CreateShaderResourceView(sampled, nullptr, cpu_srv_handle(g_d3d.scene_srv_slot));
        }
    }
    std::cout << "[D3D12] Scene: " << q.samples << "x MSAA, " << q.scale << "x the window's resolution"
              << (q == requested ? "" : " (all this graphics card can hold)") << "\n" << std::flush;
}

// The scene is in the window's image: the game goes on there, with a depth buffer of its own.
static void begin_window_drawing() {
    apply_current_render_targets();
    g_d3d.command_list->ClearDepthStencilView(current_dsv(), D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0, 0, nullptr);
    reset_draw_state_cache(false);
    emit_viewport(g_d3d.current_viewport);
    emit_scissor(g_d3d.current_scissor);
}

void resolve_d3d12_scene() {
    if (!g_d3d.initialized || !g_d3d.frame_recording || !g_d3d.scene_open || g_d3d.bound_fbo != 0) return;
    if (g_d3d.scene.upscaler) {
        upscale_scene();
        begin_window_drawing();
        return;
    }
    const uint32_t scale = g_d3d.scene.scale;
    UploadAllocation cb;
    if (scale > 1) { // reserved first: running out of room submits what was drawn so far
        if (g_d3d.srv_cursors[g_d3d.frame_index] + kMaxSamplers > kSrvPerFrame) split_command_list_and_wait();
        if (!alloc_frame_upload(256, 256, cb)) return;
    }
    g_d3d.scene_open = false; // from here on, frame buffer 0 is the back buffer

    const auto transition = [](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_d3d.command_list->ResourceBarrier(1, &b);
    };
    ID3D12Resource* color = g_d3d.scene_color.Get();
    if (g_d3d.scene.samples > 1) {
        ID3D12Resource* dst = scale > 1 ? g_d3d.scene_resolved.Get() : g_d3d.render_targets[g_d3d.frame_index].Get();
        const D3D12_RESOURCE_STATES dst_rest = scale > 1 ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_RENDER_TARGET;
        transition(color, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        transition(dst, dst_rest, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        g_d3d.command_list->ResolveSubresource(dst, 0, color, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        transition(dst, D3D12_RESOURCE_STATE_RESOLVE_DEST, dst_rest);
        transition(color, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    if (scale > 1) {
        const bool sample_color = g_d3d.scene.samples <= 1;
        if (sample_color) transition(color, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        const float constants[4] = {static_cast<float>(scale), 0.0f, 0.0f, 0.0f};
        std::memcpy(cb.cpu_ptr, constants, sizeof(constants));
        uint32_t& cursor = g_d3d.srv_cursors[g_d3d.frame_index];
        const uint32_t table = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + cursor;
        cursor += kMaxSamplers;
        for (uint32_t i = 0; i < kMaxSamplers; ++i) {
            g_d3d.device->CopyDescriptorsSimple(1, gpu_srv_cpu_handle(table + i), cpu_srv_handle(i == 0 ? g_d3d.scene_srv_slot : 0),
                                                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = current_rtv();
        const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(g_d3d.width), static_cast<float>(g_d3d.height), 0.0f, 1.0f};
        const D3D12_RECT sc{0, 0, static_cast<LONG>(g_d3d.width), static_cast<LONG>(g_d3d.height)};
        g_d3d.command_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        g_d3d.command_list->RSSetViewports(1, &vp);
        g_d3d.command_list->RSSetScissorRects(1, &sc);
        g_d3d.command_list->SetPipelineState(g_d3d.scene_downscale_pso.Get());
        g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        g_d3d.command_list->SetGraphicsRootConstantBufferView(0, cb.gpu_addr);
        g_d3d.command_list->SetGraphicsRootDescriptorTable(1, gpu_srv_gpu_handle(table));
        g_d3d.command_list->SetGraphicsRootDescriptorTable(2, g_d3d.sampler_heap->GetGPUDescriptorHandleForHeapStart());
        g_d3d.command_list->DrawInstanced(4, 1, 0, 0);

        if (sample_color) transition(color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    begin_window_drawing();
}

static void service_thumbnail_readback() {
    if (!g_d3d.thumb_pending || g_d3d.thumb_fence == 0 || g_d3d.fence->GetCompletedValue() < g_d3d.thumb_fence) return;
    g_d3d.thumb_pending = false;
    auto done = std::move(g_d3d.thumb_done);
    g_d3d.thumb_done = nullptr;
    void* mapped = nullptr;
    D3D12_RANGE range{0, static_cast<SIZE_T>(g_d3d.thumb_bytes)};
    if (!done || FAILED(g_d3d.thumb_rb->Map(0, &range, &mapped)) || !mapped) return;
    const uint8_t* src = static_cast<const uint8_t*>(mapped) + g_d3d.thumb_fp.Offset;
    const size_t pitch = g_d3d.thumb_fp.Footprint.RowPitch;
    const uint32_t sw = static_cast<uint32_t>(g_d3d.thumb_src.w), sh = static_cast<uint32_t>(g_d3d.thumb_src.h);
    src += static_cast<size_t>(g_d3d.thumb_src.y) * pitch + static_cast<size_t>(g_d3d.thumb_src.x) * 4;
    const uint32_t ow = std::min(g_d3d.thumb_out_w, sw), oh = std::min(g_d3d.thumb_out_h, sh);
    std::vector<uint8_t> out(static_cast<size_t>(ow) * oh * 4);
    // Box filter over each output pixel's footprint (the source is RGBA8).
    for (uint32_t y = 0; y < oh; ++y) {
        const uint32_t y0 = y * sh / oh, y1 = std::max(y0 + 1, (y + 1) * sh / oh);
        for (uint32_t x = 0; x < ow; ++x) {
            const uint32_t x0 = x * sw / ow, x1 = std::max(x0 + 1, (x + 1) * sw / ow);
            uint32_t acc[3] = {};
            for (uint32_t yy = y0; yy < y1; ++yy) {
                const uint8_t* row = src + yy * pitch;
                for (uint32_t xx = x0; xx < x1; ++xx) {
                    acc[0] += row[xx * 4]; acc[1] += row[xx * 4 + 1]; acc[2] += row[xx * 4 + 2];
                }
            }
            const uint32_t n = (y1 - y0) * (x1 - x0);
            uint8_t* d = &out[(static_cast<size_t>(y) * ow + x) * 4];
            d[0] = static_cast<uint8_t>(acc[0] / n); d[1] = static_cast<uint8_t>(acc[1] / n);
            d[2] = static_cast<uint8_t>(acc[2] / n); d[3] = 255;
        }
    }
    D3D12_RANGE none{0, 0};
    g_d3d.thumb_rb->Unmap(0, &none);
    done(std::move(out), ow, oh);
}

void set_d3d12_pre_overlay_hook(std::function<void()> hook) {
    g_d3d.pre_overlay_hook = std::move(hook);
}

bool capture_d3d12_thumbnail(uint32_t out_w, uint32_t out_h,
                             std::function<void(std::vector<uint8_t>&&, uint32_t, uint32_t)> done) {
    if (!g_d3d.initialized || !g_d3d.frame_recording || g_d3d.thumb_pending || !done) return false;
    if (g_d3d.main_thread_id != 0 && GetCurrentThreadId() != g_d3d.main_thread_id) return false;
    if (g_d3d.video_overlay_active || g_d3d.loading_bar_active || g_d3d.bound_fbo != 0) return false;
    resolve_d3d12_scene();
    ID3D12Resource* backbuffer = g_d3d.render_targets[g_d3d.frame_index].Get();
    if (!backbuffer) return false;
    const D3D12_RESOURCE_DESC rt_desc = backbuffer->GetDesc();
    if (!g_d3d.thumb_rb || g_d3d.thumb_src_w != rt_desc.Width || g_d3d.thumb_src_h != rt_desc.Height) {
        UINT rows = 0;
        UINT64 row_bytes = 0, total = 0;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        g_d3d.device->GetCopyableFootprints(&rt_desc, 0, 1, 0, &fp, &rows, &row_bytes, &total);
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = total;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> rb;
        if (FAILED(g_d3d.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                         nullptr, IID_PPV_ARGS(&rb)))) {
            return false;
        }
        if (g_d3d.thumb_rb) g_d3d.retired_resources[g_d3d.frame_index].push_back(std::move(g_d3d.thumb_rb));
        g_d3d.thumb_rb = std::move(rb);
        g_d3d.thumb_fp = fp;
        g_d3d.thumb_bytes = total;
        g_d3d.thumb_src_w = static_cast<uint32_t>(rt_desc.Width);
        g_d3d.thumb_src_h = rt_desc.Height;
    }
    auto barrier = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = backbuffer;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_d3d.command_list->ResourceBarrier(1, &b);
    };
    barrier(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource = backbuffer;
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION dst_loc{};
    dst_loc.pResource = g_d3d.thumb_rb.Get();
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst_loc.PlacedFootprint = g_d3d.thumb_fp;
    g_d3d.command_list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
    barrier(D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    g_d3d.thumb_src = gfx::picture_rect(g_d3d.thumb_src_w, g_d3d.thumb_src_h, g_d3d.content);
    g_d3d.thumb_out_w = out_w;
    g_d3d.thumb_out_h = out_h;
    g_d3d.thumb_done = std::move(done);
    g_d3d.thumb_fence = 0;
    g_d3d.thumb_pending = true;
    return true;
}

void begin_d3d12_frame() {
    if (!g_d3d.initialized || g_d3d.frame_recording || g_d3d.device_lost) return;
    service_thumbnail_readback();
    if (!g_d3d.tmp_audit_checked) {
        g_d3d.tmp_audit_checked = true;
        g_d3d.tmp_audit_enabled = (std::getenv("LCS_DIAG_AUDIT") != nullptr);
    }
    const auto b_t0 = g_d3d.tmp_audit_enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    g_d3d.tmp_wait_ns = 0;
    g_d3d.tmp_pso_ns = 0; g_d3d.tmp_pso_cnt = 0; g_d3d.tmp_vscomp_ns = 0;
    g_d3d.tmp_tex_ns = 0; g_d3d.tmp_tex_cnt = 0;
    g_d3d.tmp_buf_del_ns = 0; g_d3d.tmp_buf_del_cnt = 0;
    g_d3d.tmp_buf_up_ns = 0; g_d3d.tmp_vram_fail = 0; g_d3d.tmp_buf_up_bytes = 0;
    g_d3d.tmp_texwait_ns = 0; g_d3d.tmp_texwait_cnt = 0; g_d3d.tmp_texrec_ns = 0; g_d3d.tmp_texrec_cnt = 0;
    g_d3d.tmp_split_cnt = 0; g_d3d.tmp_draws = 0;
    g_d3d.tmp_pres_ns = 0;
    g_d3d.tmp_draw_ns = 0; g_d3d.tmp_ps2_ns = 0; g_d3d.tmp_exec_ns = 0;

    wait_for_frame(g_d3d.frame_index);
    if (g_d3d.tmp_audit_enabled) {
        const auto now = std::chrono::steady_clock::now();
        g_d3d.tmp_wait_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(now - b_t0).count());
        g_d3d.tmp_frame_start_ns = static_cast<uint64_t>(b_t0.time_since_epoch().count());
    }
    if (g_d3d.need_persistent_srv_gc) {
        for (uint32_t fi = 0; fi < kFrameCount; ++fi) {
            if (fi != g_d3d.frame_index) wait_for_frame(fi);
        }
        g_d3d.srv_table_cache.clear();
        g_d3d.srv2_cache.fill({});
        g_d3d.persistent_srv_cursor = 0;
        g_d3d.need_persistent_srv_gc = false;
    }
    reclaim_static_ranges();
    // Reclaim resources and CPU SRV slots retired on this frame slot after GPU fence wait.
    static const bool s_async_vram_free =
        lcs::graphics::async_vram_free_enabled(std::getenv("LCS_ASYNC_VRAM_FREE"));
    auto& ret_res = g_d3d.retired_resources[g_d3d.frame_index];
    auto& ret_col = g_d3d.retired_color_textures[g_d3d.frame_index];
    if (s_async_vram_free) {
        if (!ret_res.empty() || !ret_col.empty()) {
            std::vector<RetiredFrameResources> batch;
            batch.reserve(1);
            batch.push_back(RetiredFrameResources{std::move(ret_res), std::move(ret_col)});
            ret_res.clear();
            ret_col.clear();
            async_vram_releaser().enqueue_batch(std::move(batch));
        }
    } else if (!ret_res.empty() || !ret_col.empty()) {
        release_retired_frame(RetiredFrameResources{std::move(ret_res), std::move(ret_col)});
        ret_res.clear();
        ret_col.clear();
    }
    for (uint32_t slot : g_d3d.retired_srv_slots[g_d3d.frame_index]) {
        g_d3d.free_cpu_srv_slots.push_back(slot);
    }
    g_d3d.retired_srv_slots[g_d3d.frame_index].clear();

    g_d3d.upload_cursors[g_d3d.frame_index] = 0;
    g_d3d.srv_cursors[g_d3d.frame_index] = 0;
    g_d3d.rain_droplets_drawn_this_frame = false;
    ++g_d3d.frame_seq;

    auto& alloc = g_d3d.command_allocators[g_d3d.frame_index];
    alloc->Reset();
    g_d3d.command_list->Reset(alloc.Get(), nullptr);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = g_d3d.render_targets[g_d3d.frame_index].Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    g_d3d.command_list->ResourceBarrier(1, &barrier);

    ensure_scene_targets();
    g_d3d.scene_open = !g_d3d.scene.direct() && (!g_d3d.scene.upscaler || g_d3d.scene_expected);
    if (g_d3d.scene.upscaler) begin_upscaler_scene();
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = current_rtv();
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = current_dsv();
    g_d3d.command_list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    if (g_d3d.scene_open) {
        constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        g_d3d.command_list->ClearRenderTargetView(rtv, kBlack, 0, nullptr);
        g_d3d.command_list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0, 0, nullptr);
    }

    ID3D12DescriptorHeap* heaps[] = {g_d3d.gpu_srv_heap.Get(), g_d3d.sampler_heap.Get()};
    g_d3d.command_list->SetDescriptorHeaps(2, heaps);
    g_d3d.command_list->SetGraphicsRootSignature(g_d3d.root_signature.Get());

    g_d3d.frame_recording = true;
    g_d3d.cleared_this_frame = false;
    reset_draw_state_cache(false);
    emit_viewport(g_d3d.current_viewport);
    emit_scissor(g_d3d.current_scissor);

    flush_pending_texture_uploads();
}

void clear_d3d12_targets(bool clear_color, const float color[4],
                         bool clear_depth, float depth,
                         bool clear_stencil, uint8_t stencil) {
    if (!g_d3d.initialized) return;
    if (!g_d3d.frame_recording) begin_d3d12_frame();
    if (!g_d3d.frame_recording) return;

    if (g_d3d.bound_fbo != 0) {
        if (clear_depth && g_d3d.fbo_depth_tex_id != 0) {
            auto it = g_d3d.textures.find(g_d3d.fbo_depth_tex_id);
            if (it != g_d3d.textures.end() && it->second.is_depth && it->second.dsv_slot != 0) {
                g_d3d.command_list->ClearDepthStencilView(
                    dsv_handle(it->second.dsv_slot), D3D12_CLEAR_FLAG_DEPTH, depth, 0, 0, nullptr);
            }
        }
        return;
    }

    if (clear_color) {
        std::memcpy(g_d3d.last_clear_color, color, sizeof(g_d3d.last_clear_color));
        g_d3d.command_list->ClearRenderTargetView(current_rtv(), color, 0, nullptr);
        g_d3d.cleared_this_frame = true;
    }

    if (clear_depth && g_d3d.scene_open && g_d3d.scene.upscaler) keep_scene_depth(); // the game clears it before its HUD

    D3D12_CLEAR_FLAGS ds_flags = static_cast<D3D12_CLEAR_FLAGS>(0);
    if (clear_depth) ds_flags |= D3D12_CLEAR_FLAG_DEPTH;
    if (clear_stencil) ds_flags |= D3D12_CLEAR_FLAG_STENCIL;
    if (ds_flags != 0) {
        g_d3d.command_list->ClearDepthStencilView(current_dsv(), ds_flags, depth, stencil, 0, nullptr);
    }
}

void set_d3d12_viewport(float x, float y, float width, float height, float min_depth, float max_depth) {
    if (!g_d3d.initialized) return;
    if (!g_d3d.frame_recording) begin_d3d12_frame();
    if (!g_d3d.frame_recording) return;

    D3D12_VIEWPORT vp{x, y, width, height, min_depth, max_depth};
    g_d3d.current_viewport = vp;
    if (!g_d3d.cached_vp_valid ||
        g_d3d.cached_vp.TopLeftX != vp.TopLeftX ||
        g_d3d.cached_vp.TopLeftY != vp.TopLeftY ||
        g_d3d.cached_vp.Width    != vp.Width    ||
        g_d3d.cached_vp.Height   != vp.Height   ||
        g_d3d.cached_vp.MinDepth != vp.MinDepth ||
        g_d3d.cached_vp.MaxDepth != vp.MaxDepth) {
        emit_viewport(vp);
    }
}

void set_d3d12_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height) {
    if (!g_d3d.initialized) return;
    if (!g_d3d.frame_recording) begin_d3d12_frame();
    if (!g_d3d.frame_recording) return;

    // RenderBridge::gl_scissor already converts GL bottom-left Y to D3D12 top-left Y.
    const LONG max_w = static_cast<LONG>(active_target_width());
    const LONG max_h = static_cast<LONG>(active_target_height());
    LONG top = static_cast<LONG>(y);
    LONG bottom = static_cast<LONG>(y) + static_cast<LONG>(height);
    D3D12_RECT rect{
        std::max<LONG>(0, x),
        std::max<LONG>(0, top),
        std::min<LONG>(max_w, static_cast<LONG>(x) + static_cast<LONG>(width)),
        std::min<LONG>(max_h, bottom)
    };
    if (rect.right < rect.left) rect.right = rect.left;
    if (rect.bottom < rect.top) rect.bottom = rect.top;
    g_d3d.current_scissor = rect;
    if (!g_d3d.cached_scissor_valid ||
        g_d3d.cached_scissor.left   != rect.left   ||
        g_d3d.cached_scissor.top    != rect.top    ||
        g_d3d.cached_scissor.right  != rect.right  ||
        g_d3d.cached_scissor.bottom != rect.bottom) {
        emit_scissor(rect);
    }
}

void bind_d3d12_framebuffer(uint32_t fbo_id, uint32_t color_tex_id, uint32_t depth_tex_id,
                            uint32_t width, uint32_t height) {
    if (!g_d3d.initialized) return;
    if (!g_d3d.frame_recording) begin_d3d12_frame();
    if (!g_d3d.frame_recording) return;
    flush_pending_texture_uploads();

    if (g_d3d.fbo_depth_tex_id != 0 && (fbo_id == 0 || depth_tex_id != g_d3d.fbo_depth_tex_id)) {
        auto prev_it = g_d3d.textures.find(g_d3d.fbo_depth_tex_id);
        if (prev_it != g_d3d.textures.end() && prev_it->second.resource && prev_it->second.in_dsv_state) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = prev_it->second.resource.Get();
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_DEPTH_WRITE;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            g_d3d.command_list->ResourceBarrier(1, &b);
            prev_it->second.in_dsv_state = false;
            prev_it->second.in_srv_state = true;
        }
    }

    g_d3d.bound_fbo = fbo_id;
    g_d3d.fbo_color_tex_id = color_tex_id;
    g_d3d.fbo_depth_tex_id = depth_tex_id;
    g_d3d.fbo_width = (width > 0) ? width : g_d3d.width;
    g_d3d.fbo_height = (height > 0) ? height : g_d3d.height;

    if (fbo_id != 0 && depth_tex_id != 0) {
        auto it = g_d3d.textures.find(depth_tex_id);
        if (it != g_d3d.textures.end() && it->second.resource && it->second.is_depth) {
            if (it->second.in_srv_state) {
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource = it->second.resource.Get();
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                b.Transition.StateAfter = D3D12_RESOURCE_STATE_DEPTH_WRITE;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                g_d3d.command_list->ResourceBarrier(1, &b);
                it->second.in_srv_state = false;
                it->second.in_dsv_state = true;
            }
            if (it->second.width > 0 && it->second.height > 0) {
                g_d3d.fbo_width = it->second.width;
                g_d3d.fbo_height = it->second.height;
            }
        }
    }

    apply_current_render_targets();
    g_d3d.cached_scissor_valid = false;
    g_d3d.cached_vp_valid = false; // the scene target's scale does not apply to the shadow map
}

void set_d3d12_texture_stochastic(uint32_t tex_id, bool enabled) {
    if (tex_id != 0 && tex_id < kStochasticIdLimit) {
        g_stochastic_ids[tex_id].store(enabled ? 1 : 0, std::memory_order_relaxed);
    }
}

void set_d3d12_stochastic_mode(int mode) {
    g_stochastic_mode.store(std::clamp(mode, 0, 2), std::memory_order_relaxed);
}

void set_d3d12_anisotropy(int max_anisotropy) {
    uint32_t set = 0;
    while (set + 1 < kSamplerSets && (2 << set) <= max_anisotropy) ++set;
    if (g_aniso_sampler_set.exchange(set, std::memory_order_relaxed) != set) {
        std::cout << "[D3D12] Mipmapped textures: " << (set ? std::to_string(1u << set) + "x anisotropic" : std::string("trilinear"))
                  << " filtering.\n";
    }
}

void set_d3d12_exposure(float light) { g_d3d.exposure = light; }

void set_d3d12_color_grading(float brightness_mul, float contrast_mul, float saturation_mul) {
    const float nb = std::clamp(brightness_mul, 0.2f, 2.5f);
    const float nc = std::clamp(contrast_mul, 0.2f, 2.5f);
    const float ns = std::clamp(saturation_mul, 0.0f, 3.0f);
    if (nb != g_d3d.color_grade_brightness || nc != g_d3d.color_grade_contrast || ns != g_d3d.color_grade_saturation) {
        g_d3d.color_grade_brightness = nb;
        g_d3d.color_grade_contrast = nc;
        g_d3d.color_grade_saturation = ns;
        g_d3d.cached_grade_dirty = true;
    }
}

namespace {

bool ensure_ps2_post_process_resources() {
    if (!g_d3d.initialized || g_d3d.width == 0 || g_d3d.height == 0) return false;

    if (!g_d3d.ps2_radiosity_pso || !g_d3d.ps2_composite_pso) {
        static constexpr const char* kPs2FullscreenVS = R"(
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
                float4 c_shake;  // xy: screen-space speed shake (UV)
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
                    // High-speed zoom blur toward the centre, strongest at the sides (PS2 / GTA SA
                    // SpeedFX). The SpeedFX shake moves only these streaks: the centre stays still.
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

                // c_blur_rgb is CTimeCycle BlurRGB (= (255 - FinalColour) / 255 from PS2 GS subtractive blending),
                // producing LCS's classic cool blueish-cyan daylight filter and warm amber sunset filter.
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

        ComPtr<ID3DBlob> vs_blob, rad_ps_blob, comp_ps_blob, err_blob;
        UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
        if (FAILED(D3DCompile(kPs2FullscreenVS, std::strlen(kPs2FullscreenVS), nullptr, nullptr, nullptr,
                              "main", "vs_5_0", flags, 0, &vs_blob, &err_blob))) {
            std::cerr << "[D3D12] PS2 VS compile error: "
                      << (err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "unknown") << "\n";
            return false;
        }
        err_blob.Reset();
        if (FAILED(D3DCompile(kPs2RadiosityPS, std::strlen(kPs2RadiosityPS), nullptr, nullptr, nullptr,
                              "main", "ps_5_0", flags, 0, &rad_ps_blob, &err_blob))) {
            std::cerr << "[D3D12] PS2 Radiosity PS compile error: "
                      << (err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "unknown") << "\n";
            return false;
        }
        err_blob.Reset();
        if (FAILED(D3DCompile(kPs2CompositePS, std::strlen(kPs2CompositePS), nullptr, nullptr, nullptr,
                              "main", "ps_5_0", flags, 0, &comp_ps_blob, &err_blob))) {
            std::cerr << "[D3D12] PS2 Composite PS compile error: "
                      << (err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "unknown") << "\n";
            return false;
        }

        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = g_d3d.root_signature.Get();
        desc.VS = {vs_blob->GetBufferPointer(), vs_blob->GetBufferSize()};
        desc.PS = {rad_ps_blob->GetBufferPointer(), rad_ps_blob->GetBufferSize()};
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = UINT_MAX;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = FALSE;
        desc.DepthStencilState.DepthEnable = FALSE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;

        if (FAILED(g_d3d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&g_d3d.ps2_radiosity_pso)))) {
            return false;
        }
        desc.PS = {comp_ps_blob->GetBufferPointer(), comp_ps_blob->GetBufferSize()};
        if (FAILED(g_d3d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&g_d3d.ps2_composite_pso)))) {
            return false;
        }
    }

    if (!g_d3d.ps2_rtv_heap) {
        D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
        rtv_desc.NumDescriptors = 1;
        rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        if (FAILED(g_d3d.device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&g_d3d.ps2_rtv_heap)))) {
            return false;
        }
    }
    auto alloc_srv_slot = [](uint32_t& slot) -> bool {
        if (slot != 0) return true;
        if (!g_d3d.free_cpu_srv_slots.empty()) {
            slot = g_d3d.free_cpu_srv_slots.back();
            g_d3d.free_cpu_srv_slots.pop_back();
            return true;
        }
        if (g_d3d.next_cpu_srv_slot >= kMaxCpuTextures) return false;
        slot = g_d3d.next_cpu_srv_slot++;
        return true;
    };
    if (!alloc_srv_slot(g_d3d.ps2_scene_copy_srv_slot) ||
        !alloc_srv_slot(g_d3d.ps2_radiosity_srv_slot) ||
        !alloc_srv_slot(g_d3d.ps2_history_srv_slot)) {
        return false;
    }

    if (g_d3d.ps2_scene_copy_tex && g_d3d.ps2_radiosity_tex && g_d3d.ps2_history_tex &&
        g_d3d.ps2_tex_width == g_d3d.width && g_d3d.ps2_tex_height == g_d3d.height) {
        return true;
    }

    if (g_d3d.ps2_scene_copy_tex) {
        g_d3d.retired_resources[g_d3d.frame_index].push_back(std::move(g_d3d.ps2_scene_copy_tex));
    }
    if (g_d3d.ps2_radiosity_tex) {
        g_d3d.retired_resources[g_d3d.frame_index].push_back(std::move(g_d3d.ps2_radiosity_tex));
    }
    if (g_d3d.ps2_history_tex) {
        g_d3d.retired_resources[g_d3d.frame_index].push_back(std::move(g_d3d.ps2_history_tex));
    }

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    auto create_tex2d = [&](uint32_t w, uint32_t h, bool allow_rt, ComPtr<ID3D12Resource>& out_res) -> bool {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = std::max(1u, w);
        desc.Height = std::max(1u, h);
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Flags = allow_rt ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE;
        return SUCCEEDED(g_d3d.device->CreateCommittedResource(
            &heap_props, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
            IID_PPV_ARGS(&out_res)));
    };

    const uint32_t rad_w = std::max(1u, g_d3d.width / 4u);
    const uint32_t rad_h = std::max(1u, g_d3d.height / 4u);
    if (!create_tex2d(g_d3d.width, g_d3d.height, false, g_d3d.ps2_scene_copy_tex) ||
        !create_tex2d(rad_w, rad_h, true, g_d3d.ps2_radiosity_tex) ||
        !create_tex2d(g_d3d.width, g_d3d.height, false, g_d3d.ps2_history_tex)) {
        return false;
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv_desc.Texture2D.MipLevels = 1;

    g_d3d.device->CreateShaderResourceView(
        g_d3d.ps2_scene_copy_tex.Get(), &srv_desc, cpu_srv_handle(g_d3d.ps2_scene_copy_srv_slot));
    g_d3d.device->CreateShaderResourceView(
        g_d3d.ps2_radiosity_tex.Get(), &srv_desc, cpu_srv_handle(g_d3d.ps2_radiosity_srv_slot));
    g_d3d.device->CreateShaderResourceView(
        g_d3d.ps2_history_tex.Get(), &srv_desc, cpu_srv_handle(g_d3d.ps2_history_srv_slot));
    g_d3d.device->CreateRenderTargetView(
        g_d3d.ps2_radiosity_tex.Get(), nullptr, g_d3d.ps2_rtv_heap->GetCPUDescriptorHandleForHeapStart());

    g_d3d.ps2_tex_width = g_d3d.width;
    g_d3d.ps2_tex_height = g_d3d.height;
    g_d3d.ps2_history_valid = false;
    return true;
}

} // namespace

// The pause menu's hub shows the game blurred behind its panel, as GTA VI's does. Reuses the PS2
// pipeline's full-size scene copy and quarter-size target: the finished frame is copied, reduced to a
// quarter with a wide 20-tap filter, then drawn back over the frame through a 13-tap disc, mixed in by
// `amount` (eased by the menu).
static bool ensure_menu_blur_resources() {
    if (!ensure_ps2_post_process_resources()) return false;
    if (g_d3d.menu_blur_down_pso && g_d3d.menu_blur_up_pso) return true;
    static constexpr const char* kVS = R"(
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
    static constexpr const char* kDownPS = R"(
        cbuffer MenuBlurCB : register(b0) { float4 texel; };   // xy: one full-size texel
        Texture2D scene_tex : register(t0);
        SamplerState lin_clamp : register(s0);
        struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
        float4 main(VSOut i) : SV_TARGET {
            float2 t = texel.xy;
            float3 c = scene_tex.Sample(lin_clamp, i.uv + t * float2(-1.0, -1.0)).rgb +
                       scene_tex.Sample(lin_clamp, i.uv + t * float2( 1.0, -1.0)).rgb +
                       scene_tex.Sample(lin_clamp, i.uv + t * float2(-1.0,  1.0)).rgb +
                       scene_tex.Sample(lin_clamp, i.uv + t * float2( 1.0,  1.0)).rgb;
            float3 r1 = 0, r2 = 0;
            [unroll] for (int k = 0; k < 8; ++k) {
                float a = k * 0.785398f + 0.39f;
                float2 d = float2(cos(a), sin(a));
                r1 += scene_tex.Sample(lin_clamp, i.uv + d * t * 5.0f).rgb;
                r2 += scene_tex.Sample(lin_clamp, i.uv + d.yx * float2(1.0, -1.0) * t * 10.0f).rgb;
            }
            return float4(c * 0.25f * 0.36f + r1 * 0.125f * 0.36f + r2 * 0.125f * 0.28f, 1.0f);
        }
    )";
    static constexpr const char* kUpPS = R"(
        cbuffer MenuBlurCB : register(b0) { float4 qtexel; float4 amount; };  // qtexel.xy: a quarter-size texel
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
    ComPtr<ID3DBlob> vs, down, up, err;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    auto compile = [&](const char* src, const char* target, ComPtr<ID3DBlob>& out) {
        err.Reset();
        if (FAILED(D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, "main", target, flags, 0, &out, &err))) {
            std::cerr << "[D3D12] Menu blur shader error: "
                      << (err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown") << "\n";
            return false;
        }
        return true;
    };
    if (!compile(kVS, "vs_5_0", vs) || !compile(kDownPS, "ps_5_0", down) || !compile(kUpPS, "ps_5_0", up)) return false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = g_d3d.root_signature.Get();
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {down->GetBufferPointer(), down->GetBufferSize()};
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = FALSE;
    desc.DepthStencilState.DepthEnable = FALSE;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    if (FAILED(g_d3d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&g_d3d.menu_blur_down_pso)))) return false;
    desc.PS = {up->GetBufferPointer(), up->GetBufferSize()};
    return SUCCEEDED(g_d3d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&g_d3d.menu_blur_up_pso)));
}

static void apply_menu_blur(float amount) {
    if (amount <= 0.003f || !g_d3d.initialized || !g_d3d.frame_recording) return;
    if (g_d3d.video_overlay_active || g_d3d.loading_bar_active || g_d3d.bound_fbo != 0) return;
    if (!ensure_menu_blur_resources()) return;
    if (g_d3d.upload_cursors[g_d3d.frame_index] + 512 > kUploadBytesPerFrame ||
        g_d3d.srv_cursors[g_d3d.frame_index] + 2 * kMaxSamplers > kSrvPerFrame) {
        split_command_list_and_wait();
    }
    ID3D12Resource* backbuffer = g_d3d.render_targets[g_d3d.frame_index].Get();
    if (!backbuffer) return;
    auto transition = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_d3d.command_list->ResourceBarrier(1, &b);
    };
    ID3D12DescriptorHeap* heaps[] = {g_d3d.gpu_srv_heap.Get(), g_d3d.sampler_heap.Get()};
    g_d3d.command_list->SetDescriptorHeaps(2, heaps);
    g_d3d.command_list->SetGraphicsRootSignature(g_d3d.root_signature.Get());

    transition(backbuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(g_d3d.ps2_scene_copy_tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    g_d3d.command_list->CopyResource(g_d3d.ps2_scene_copy_tex.Get(), backbuffer);
    transition(g_d3d.ps2_scene_copy_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

    D3D12_GPU_DESCRIPTOR_HANDLE clamp_samp_gpu = g_d3d.sampler_heap->GetGPUDescriptorHandleForHeapStart();
    clamp_samp_gpu.ptr += static_cast<SIZE_T>(4) * 8 * g_d3d.sampler_descriptor_size;
    auto bind_table = [&](uint32_t t0_slot, uint32_t t1_slot) {
        uint32_t& srv_cursor = g_d3d.srv_cursors[g_d3d.frame_index];
        const uint32_t dst = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + srv_cursor;
        srv_cursor += kMaxSamplers;
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, kMaxSamplers> src_handles;
        std::array<UINT, kMaxSamplers> src_sizes;
        for (uint32_t i = 0; i < kMaxSamplers; ++i) src_handles[i] = cpu_srv_handle(i == 0 ? t0_slot : (i == 1 ? t1_slot : 0));
        src_sizes.fill(1);
        D3D12_CPU_DESCRIPTOR_HANDLE dst_start = gpu_srv_cpu_handle(dst);
        UINT dst_size = kMaxSamplers;
        g_d3d.device->CopyDescriptors(1, &dst_start, &dst_size, kMaxSamplers, src_handles.data(), src_sizes.data(),
                                      D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        g_d3d.command_list->SetGraphicsRootDescriptorTable(1, gpu_srv_gpu_handle(dst));
    };

    // 1. Scene -> quarter-size target
    const uint32_t qw = std::max(1u, g_d3d.width / 4u), qh = std::max(1u, g_d3d.height / 4u);
    UploadAllocation down_cb;
    if (!alloc_upload_slice(256, 256, down_cb)) return;
    const float down_data[4] = {1.0f / static_cast<float>(g_d3d.width), 1.0f / static_cast<float>(g_d3d.height), 0.0f, 0.0f};
    std::memcpy(down_cb.cpu_ptr, down_data, sizeof(down_data));
    transition(g_d3d.ps2_radiosity_tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE q_rtv = g_d3d.ps2_rtv_heap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_VIEWPORT q_vp{0.0f, 0.0f, static_cast<float>(qw), static_cast<float>(qh), 0.0f, 1.0f};
    const D3D12_RECT q_sc{0, 0, static_cast<LONG>(qw), static_cast<LONG>(qh)};
    g_d3d.command_list->OMSetRenderTargets(1, &q_rtv, FALSE, nullptr);
    g_d3d.command_list->RSSetViewports(1, &q_vp);
    g_d3d.command_list->RSSetScissorRects(1, &q_sc);
    g_d3d.command_list->SetPipelineState(g_d3d.menu_blur_down_pso.Get());
    g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_d3d.command_list->SetGraphicsRootConstantBufferView(0, down_cb.gpu_addr);
    bind_table(g_d3d.ps2_scene_copy_srv_slot, 0);
    g_d3d.command_list->SetGraphicsRootDescriptorTable(2, clamp_samp_gpu);
    g_d3d.command_list->DrawInstanced(4, 1, 0, 0);
    transition(g_d3d.ps2_radiosity_tex.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    // 2. Quarter -> frame, mixed with the sharp copy by `amount`
    UploadAllocation up_cb;
    if (!alloc_upload_slice(256, 256, up_cb)) return;
    const float up_data[8] = {1.0f / static_cast<float>(qw), 1.0f / static_cast<float>(qh), 0.0f, 0.0f,
                              std::clamp(amount, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f};
    std::memcpy(up_cb.cpu_ptr, up_data, sizeof(up_data));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = current_rtv();
    const D3D12_VIEWPORT full_vp{0.0f, 0.0f, static_cast<float>(g_d3d.width), static_cast<float>(g_d3d.height), 0.0f, 1.0f};
    const D3D12_RECT full_sc{0, 0, static_cast<LONG>(g_d3d.width), static_cast<LONG>(g_d3d.height)};
    g_d3d.command_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    g_d3d.command_list->RSSetViewports(1, &full_vp);
    g_d3d.command_list->RSSetScissorRects(1, &full_sc);
    g_d3d.command_list->SetPipelineState(g_d3d.menu_blur_up_pso.Get());
    g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_d3d.command_list->SetGraphicsRootConstantBufferView(0, up_cb.gpu_addr);
    bind_table(g_d3d.ps2_scene_copy_srv_slot, g_d3d.ps2_radiosity_srv_slot);
    g_d3d.command_list->SetGraphicsRootDescriptorTable(2, clamp_samp_gpu);
    g_d3d.command_list->DrawInstanced(4, 1, 0, 0);
    reset_draw_state_cache(false);
}

static void apply_exposure() {
    if (g_d3d.exposure == 1.0f || !g_d3d.initialized || !g_d3d.frame_recording) return;
    if (g_d3d.video_overlay_active || g_d3d.loading_bar_active || g_d3d.bound_fbo != 0) return;
    if (!ensure_ps2_post_process_resources() ||
        !create_fullscreen_pso(gfx::kExposurePS, "Exposure", g_d3d.exposure_pso)) return;
    if (g_d3d.upload_cursors[g_d3d.frame_index] + 512 > kUploadBytesPerFrame ||
        g_d3d.srv_cursors[g_d3d.frame_index] + kMaxSamplers > kSrvPerFrame) {
        split_command_list_and_wait();
    }
    ID3D12Resource* backbuffer = g_d3d.render_targets[g_d3d.frame_index].Get();
    UploadAllocation cb;
    if (!backbuffer || !alloc_upload_slice(256, 256, cb)) return;
    std::memcpy(cb.cpu_ptr, &g_d3d.exposure, sizeof(float));

    auto transition = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_d3d.command_list->ResourceBarrier(1, &b);
    };
    transition(backbuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(g_d3d.ps2_scene_copy_tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    g_d3d.command_list->CopyResource(g_d3d.ps2_scene_copy_tex.Get(), backbuffer);
    transition(g_d3d.ps2_scene_copy_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

    ID3D12DescriptorHeap* heaps[] = {g_d3d.gpu_srv_heap.Get(), g_d3d.sampler_heap.Get()};
    g_d3d.command_list->SetDescriptorHeaps(2, heaps);
    g_d3d.command_list->SetGraphicsRootSignature(g_d3d.root_signature.Get());
    uint32_t& cursor = g_d3d.srv_cursors[g_d3d.frame_index];
    const uint32_t table = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + cursor;
    cursor += kMaxSamplers;
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        g_d3d.device->CopyDescriptorsSimple(1, gpu_srv_cpu_handle(table + i), cpu_srv_handle(i == 0 ? g_d3d.ps2_scene_copy_srv_slot : 0),
                                            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = current_rtv();
    const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(g_d3d.width), static_cast<float>(g_d3d.height), 0.0f, 1.0f};
    const D3D12_RECT sc{0, 0, static_cast<LONG>(g_d3d.width), static_cast<LONG>(g_d3d.height)};
    g_d3d.command_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    g_d3d.command_list->RSSetViewports(1, &vp);
    g_d3d.command_list->RSSetScissorRects(1, &sc);
    g_d3d.command_list->SetPipelineState(g_d3d.exposure_pso.Get());
    g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_d3d.command_list->SetGraphicsRootConstantBufferView(0, cb.gpu_addr);
    g_d3d.command_list->SetGraphicsRootDescriptorTable(1, gpu_srv_gpu_handle(table));
    g_d3d.command_list->SetGraphicsRootDescriptorTable(2, g_d3d.sampler_heap->GetGPUDescriptorHandleForHeapStart());
    g_d3d.command_list->DrawInstanced(4, 1, 0, 0);
    reset_draw_state_cache(false);
}

static bool ensure_rain_droplet_resources() {
    if (!ensure_ps2_post_process_resources()) return false;
    if (g_d3d.rain_droplet_pso) return true;

    static constexpr const char* kDropVS = R"(
        struct VSIn {
            float2 pos    : POSITION;
            float2 local  : TEXCOORD0;
            float4 uvRect : TEXCOORD1;
            float4 props  : TEXCOORD2;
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

    auto compile = [](const char* src, const char* target, ComPtr<ID3DBlob>& out) -> bool {
        ComPtr<ID3DBlob> err;
        HRESULT hr = D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, "main", target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err);
        if (FAILED(hr) && err) {
            std::cerr << "[D3D12] Rain droplet shader compile error: "
                      << static_cast<const char*>(err->GetBufferPointer()) << "\n";
        }
        return SUCCEEDED(hr);
    };
    ComPtr<ID3DBlob> vs, ps;
    if (!compile(kDropVS, "vs_5_0", vs) || !compile(kDropPS, "ps_5_0", ps)) return false;

    static constexpr D3D12_INPUT_ELEMENT_DESC kLayout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = g_d3d.root_signature.Get();
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    desc.InputLayout = {kLayout, static_cast<UINT>(std::size(kLayout))};
    desc.BlendState.RenderTarget[0].BlendEnable = TRUE;
    desc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
    desc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    desc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    desc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = FALSE;
    desc.DepthStencilState.DepthEnable = FALSE;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    const HRESULT hr_pso = g_d3d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&g_d3d.rain_droplet_pso));
    if (FAILED(hr_pso)) {
        std::cerr << "[D3D12] Failed to create rain droplet PSO (hr=0x" << std::hex << hr_pso << std::dec << ").\n";
        return false;
    }
    return true;
}

static void draw_d3d12_rain_droplets_internal(bool copy_backbuffer) {
    if (!g_d3d.initialized || !g_d3d.frame_recording || g_d3d.rain_droplets_drawn_this_frame) return;
    if (g_d3d.video_overlay_active || g_d3d.loading_bar_active || g_d3d.bound_fbo != 0) return;

    std::vector<float> local_drops;
    {
        std::lock_guard<std::mutex> lk(g_d3d.rain_droplets_mtx);
        if (g_d3d.rain_droplets_7f.empty()) return;
        local_drops = g_d3d.rain_droplets_7f;
    }
    const size_t drop_count = local_drops.size() / 7;
    if (drop_count == 0) return;
    if (!ensure_rain_droplet_resources()) return;

    struct DropVertex {
        float pos[2];
        float local[2];
        float uv_rect[4];
        float props[4];
    };
    const size_t vert_count = drop_count * 6;
    const size_t vb_bytes = vert_count * sizeof(DropVertex);
    if (g_d3d.upload_cursors[g_d3d.frame_index] + vb_bytes + 512 > kUploadBytesPerFrame ||
        g_d3d.srv_cursors[g_d3d.frame_index] + kMaxSamplers > kSrvPerFrame) {
        split_command_list_and_wait();
    }

    ID3D12Resource* backbuffer = g_d3d.render_targets[g_d3d.frame_index].Get();
    if (!backbuffer) return;

    auto transition = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_d3d.command_list->ResourceBarrier(1, &b);
    };

    if (copy_backbuffer) {
        transition(backbuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(g_d3d.ps2_scene_copy_tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        g_d3d.command_list->CopyResource(g_d3d.ps2_scene_copy_tex.Get(), backbuffer);
        transition(g_d3d.ps2_scene_copy_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }

    UploadAllocation cb_alloc{}, vb_alloc{};
    if (!alloc_upload_slice(256, 256, cb_alloc) || !alloc_upload_slice(vb_bytes, 16, vb_alloc)) return;

    const float w = static_cast<float>(std::max(1u, g_d3d.width));
    const float h = static_cast<float>(std::max(1u, g_d3d.height));
    const float inv_aspect = h / w;
    const float cb_data[8] = {0.0f, 0.0f, 1.0f, 1.0f, 1.0f / w, 1.0f / h, w / h, 0.0f};
    std::memcpy(cb_alloc.cpu_ptr, cb_data, sizeof(cb_data));

    auto* verts = reinterpret_cast<DropVertex*>(vb_alloc.cpu_ptr);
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

    uint32_t& srv_cursor = g_d3d.srv_cursors[g_d3d.frame_index];
    const uint32_t srv_dst = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + srv_cursor;
    srv_cursor += kMaxSamplers;
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, kMaxSamplers> src_handles;
    std::array<UINT, kMaxSamplers> src_sizes;
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        src_handles[i] = cpu_srv_handle(i == 0 ? g_d3d.ps2_scene_copy_srv_slot : 0);
        src_sizes[i] = 1;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE dst_start = gpu_srv_cpu_handle(srv_dst);
    UINT dst_size = kMaxSamplers;
    g_d3d.device->CopyDescriptors(
        1, &dst_start, &dst_size,
        kMaxSamplers, src_handles.data(), src_sizes.data(),
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_GPU_DESCRIPTOR_HANDLE clamp_samp_gpu = g_d3d.sampler_heap->GetGPUDescriptorHandleForHeapStart();
    clamp_samp_gpu.ptr += static_cast<SIZE_T>(4) * 8 * g_d3d.sampler_descriptor_size;

    ID3D12DescriptorHeap* heaps[] = {g_d3d.gpu_srv_heap.Get(), g_d3d.sampler_heap.Get()};
    g_d3d.command_list->SetDescriptorHeaps(2, heaps);
    g_d3d.command_list->SetGraphicsRootSignature(g_d3d.root_signature.Get());
    const D3D12_VIEWPORT full_vp{0.0f, 0.0f, w, h, 0.0f, 1.0f};
    const D3D12_RECT full_sc{0, 0, static_cast<LONG>(g_d3d.width), static_cast<LONG>(g_d3d.height)};
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = current_rtv();
    g_d3d.command_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    g_d3d.command_list->RSSetViewports(1, &full_vp);
    g_d3d.command_list->RSSetScissorRects(1, &full_sc);
    g_d3d.command_list->SetPipelineState(g_d3d.rain_droplet_pso.Get());
    g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW vbv{vb_alloc.gpu_addr, static_cast<UINT>(vb_bytes), sizeof(DropVertex)};
    g_d3d.command_list->IASetVertexBuffers(0, 1, &vbv);
    g_d3d.command_list->SetGraphicsRootConstantBufferView(0, cb_alloc.gpu_addr);
    g_d3d.command_list->SetGraphicsRootDescriptorTable(1, gpu_srv_gpu_handle(srv_dst));
    g_d3d.command_list->SetGraphicsRootDescriptorTable(2, clamp_samp_gpu);
    g_d3d.command_list->DrawInstanced(static_cast<UINT>(vert_count), 1, 0, 0);

    g_d3d.rain_droplets_drawn_this_frame = true;
}

void set_d3d12_rain_droplets(const float* packed_7f, size_t count) {
    std::lock_guard<std::mutex> lk(g_d3d.rain_droplets_mtx);
    if (!packed_7f || count == 0) {
        g_d3d.rain_droplets_7f.clear();
        return;
    }
    const size_t capped = std::min<size_t>(count, 640);
    g_d3d.rain_droplets_7f.assign(packed_7f, packed_7f + capped * 7);
}

static void paint_content_bars() {
    if (g_d3d.video_overlay_active || g_d3d.scene_open) return;
    constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (const gfx::PixelRect& r : gfx::content_bars(g_d3d.width, g_d3d.height, g_d3d.content)) {
        const D3D12_RECT rect{r.x, r.y, r.x + r.w, r.y + r.h};
        if (r.w > 0 && r.h > 0) g_d3d.command_list->ClearRenderTargetView(current_rtv(), kBlack, 1, &rect);
    }
}

void apply_d3d12_ps2_post_process(const Ps2PostProcessParams& params) {
    if (g_d3d.main_thread_id == 0 || GetCurrentThreadId() == g_d3d.main_thread_id) resolve_d3d12_scene();
    if (!params.enabled || !g_d3d.initialized || !g_d3d.frame_recording) return;
    if (g_d3d.main_thread_id != 0 && GetCurrentThreadId() != g_d3d.main_thread_id) return;
    if (g_d3d.video_overlay_active || g_d3d.loading_bar_active || g_d3d.bound_fbo != 0) return;
    TmpScopedNsTimer ps2_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_ps2_ns);

    flush_pending_texture_uploads();

    if (!ensure_ps2_post_process_resources()) return;
    paint_content_bars(); // before the blur and the glow spread the picture

    if (g_d3d.upload_cursors[g_d3d.frame_index] + 512 > kUploadBytesPerFrame ||
        g_d3d.srv_cursors[g_d3d.frame_index] + 2 * kMaxSamplers > kSrvPerFrame) {
        split_command_list_and_wait();
    }

    ID3D12DescriptorHeap* heaps[] = {g_d3d.gpu_srv_heap.Get(), g_d3d.sampler_heap.Get()};
    g_d3d.command_list->SetDescriptorHeaps(2, heaps);
    g_d3d.command_list->SetGraphicsRootSignature(g_d3d.root_signature.Get());

    ID3D12Resource* backbuffer = g_d3d.render_targets[g_d3d.frame_index].Get();
    if (!backbuffer) return;

    auto transition = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_d3d.command_list->ResourceBarrier(1, &b);
    };

    transition(backbuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(g_d3d.ps2_scene_copy_tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    g_d3d.command_list->CopyResource(g_d3d.ps2_scene_copy_tex.Get(), backbuffer);
    transition(g_d3d.ps2_scene_copy_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    if (!g_d3d.ps2_history_valid || params.reset_history) {
        transition(g_d3d.ps2_history_tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        g_d3d.command_list->CopyResource(g_d3d.ps2_history_tex.Get(), backbuffer);
        transition(g_d3d.ps2_history_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        g_d3d.ps2_history_valid = true;
    }

    transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

    const float inv_w = 1.0f / static_cast<float>(std::max(1u, g_d3d.width));
    const float inv_h = 1.0f / static_cast<float>(std::max(1u, g_d3d.height));
    const float ps2_sub_u = 0.188f / 640.0f;
    const float ps2_sub_v = 0.188f / 448.0f;

    D3D12_GPU_DESCRIPTOR_HANDLE clamp_samp_gpu = g_d3d.sampler_heap->GetGPUDescriptorHandleForHeapStart();
    clamp_samp_gpu.ptr += static_cast<SIZE_T>(4) * 8 * g_d3d.sampler_descriptor_size;

    if (params.radiosity_intensity > 0.001f) {
        UploadAllocation rad_cb;
        if (alloc_upload_slice(256, 256, rad_cb)) {
            const float cb_data[4] = {inv_w, inv_h, ps2_sub_u, ps2_sub_v};
            std::memcpy(rad_cb.cpu_ptr, cb_data, sizeof(cb_data));

            uint32_t& srv_cursor = g_d3d.srv_cursors[g_d3d.frame_index];
            const uint32_t rad_srv_dst = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + srv_cursor;
            srv_cursor += kMaxSamplers;

            std::array<D3D12_CPU_DESCRIPTOR_HANDLE, kMaxSamplers> src_handles;
            std::array<UINT, kMaxSamplers> src_sizes;
            for (uint32_t i = 0; i < kMaxSamplers; ++i) {
                src_handles[i] = cpu_srv_handle(i == 0 ? g_d3d.ps2_scene_copy_srv_slot : 0);
                src_sizes[i] = 1;
            }
            D3D12_CPU_DESCRIPTOR_HANDLE dst_start = gpu_srv_cpu_handle(rad_srv_dst);
            UINT dst_size = kMaxSamplers;
            g_d3d.device->CopyDescriptors(
                1, &dst_start, &dst_size,
                kMaxSamplers, src_handles.data(), src_sizes.data(),
                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

            transition(g_d3d.ps2_radiosity_tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

            const uint32_t rad_w = std::max(1u, g_d3d.width / 4u);
            const uint32_t rad_h = std::max(1u, g_d3d.height / 4u);
            const D3D12_VIEWPORT rad_vp{0.0f, 0.0f, static_cast<float>(rad_w), static_cast<float>(rad_h), 0.0f, 1.0f};
            const D3D12_RECT rad_sc{0, 0, static_cast<LONG>(rad_w), static_cast<LONG>(rad_h)};
            const D3D12_CPU_DESCRIPTOR_HANDLE rad_rtv = g_d3d.ps2_rtv_heap->GetCPUDescriptorHandleForHeapStart();

            g_d3d.command_list->OMSetRenderTargets(1, &rad_rtv, FALSE, nullptr);
            g_d3d.command_list->RSSetViewports(1, &rad_vp);
            g_d3d.command_list->RSSetScissorRects(1, &rad_sc);
            g_d3d.command_list->SetPipelineState(g_d3d.ps2_radiosity_pso.Get());
            g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            g_d3d.command_list->SetGraphicsRootConstantBufferView(0, rad_cb.gpu_addr);
            g_d3d.command_list->SetGraphicsRootDescriptorTable(1, gpu_srv_gpu_handle(rad_srv_dst));
            g_d3d.command_list->SetGraphicsRootDescriptorTable(2, clamp_samp_gpu);
            g_d3d.command_list->DrawInstanced(4, 1, 0, 0);

            transition(g_d3d.ps2_radiosity_tex.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    }

    UploadAllocation comp_cb;
    if (alloc_upload_slice(256, 256, comp_cb)) {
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

        // speed_shake_uv is in screen-height units on both axes: the same pixels on x and y
        cb.shake[0] = params.speed_shake_uv[0] * static_cast<float>(g_d3d.height) / static_cast<float>(std::max(1u, g_d3d.width));
        cb.shake[1] = params.speed_shake_uv[1];

        std::memcpy(comp_cb.cpu_ptr, &cb, sizeof(cb));

        uint32_t& srv_cursor = g_d3d.srv_cursors[g_d3d.frame_index];
        const uint32_t comp_srv_dst = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + srv_cursor;
        srv_cursor += kMaxSamplers;

        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, kMaxSamplers> src_handles;
        std::array<UINT, kMaxSamplers> src_sizes;
        src_handles[0] = cpu_srv_handle(g_d3d.ps2_scene_copy_srv_slot);
        src_handles[1] = cpu_srv_handle(g_d3d.ps2_radiosity_srv_slot);
        src_handles[2] = cpu_srv_handle(g_d3d.ps2_history_srv_slot);
        for (uint32_t i = 3; i < kMaxSamplers; ++i) {
            src_handles[i] = cpu_srv_handle(0);
        }
        src_sizes.fill(1);

        D3D12_CPU_DESCRIPTOR_HANDLE dst_start = gpu_srv_cpu_handle(comp_srv_dst);
        UINT dst_size = kMaxSamplers;
        g_d3d.device->CopyDescriptors(
            1, &dst_start, &dst_size,
            kMaxSamplers, src_handles.data(), src_sizes.data(),
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        const D3D12_VIEWPORT full_vp{0.0f, 0.0f, static_cast<float>(g_d3d.width), static_cast<float>(g_d3d.height), 0.0f, 1.0f};
        const D3D12_RECT full_sc{0, 0, static_cast<LONG>(g_d3d.width), static_cast<LONG>(g_d3d.height)};
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = current_rtv();

        g_d3d.command_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        g_d3d.command_list->RSSetViewports(1, &full_vp);
        g_d3d.command_list->RSSetScissorRects(1, &full_sc);
        g_d3d.command_list->SetPipelineState(g_d3d.ps2_composite_pso.Get());
        g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        g_d3d.command_list->SetGraphicsRootConstantBufferView(0, comp_cb.gpu_addr);
        g_d3d.command_list->SetGraphicsRootDescriptorTable(1, gpu_srv_gpu_handle(comp_srv_dst));
        g_d3d.command_list->SetGraphicsRootDescriptorTable(2, clamp_samp_gpu);
        g_d3d.command_list->DrawInstanced(4, 1, 0, 0);
    }

    transition(backbuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(g_d3d.ps2_history_tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    g_d3d.command_list->CopyResource(g_d3d.ps2_history_tex.Get(), backbuffer);
    transition(g_d3d.ps2_history_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

    // Draw pre-HUD screen rain droplets refracting the post-processed 3D scene.
    draw_d3d12_rain_droplets_internal(/*copy_backbuffer=*/true);

    apply_current_render_targets();
    g_d3d.command_list->RSSetViewports(1, &g_d3d.current_viewport);
    g_d3d.command_list->RSSetScissorRects(1, &g_d3d.current_scissor);
    reset_draw_state_cache(false);
    g_d3d.cached_vp = g_d3d.current_viewport;
    g_d3d.cached_vp_valid = true;
    g_d3d.cached_scissor = g_d3d.current_scissor;
    g_d3d.cached_scissor_valid = true;
}

static inline void invalidate_program_caches(uint32_t prog_id) {
    if (g_d3d.last_pso_key_valid && g_d3d.last_pso_key.prog_id == prog_id) {
        g_d3d.last_pso_key_valid = false;
    }
    for (auto& e : g_d3d.fast_pso_cache) {
        if (e.valid && e.key.prog_id == prog_id) e.valid = false;
    }
    for (auto& e : g_d3d.fast_vao_cache) {
        if (e.valid && e.prog_id == prog_id) e.valid = false;
    }
    for (auto& e : g_d3d.fast_state_pso_cache) {
        if (e.valid && e.prog_id == prog_id) e.valid = false;
    }
}

bool register_d3d12_program(uint32_t prog_id, const TranslatedProgramHLSL& translated) {
    if (!g_d3d.initialized) return false;

    D3D12ProgramEntry entry;
    entry.attribs = translated.attribs;
    entry.vs_preprocessed = translated.vs_preprocessed;
    entry.fs_preprocessed = translated.fs_preprocessed;
    entry.bound_attribs = translated.bound_attribs;
    entry.matrices = fsr::ProgramInfo::of(translated);

    UINT compile_flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL2;
    ComPtr<ID3DBlob> err_blob;

    HRESULT hr = shader_cache().compile(translated.vs_hlsl.data(), translated.vs_hlsl.size(), "main", "vs_5_0",
                                        compile_flags, entry.vs_bytecode, err_blob);
    if (FAILED(hr)) {
        std::cerr << "[D3D12] VS compile failed for program " << prog_id << ": "
                  << (err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "unknown") << "\n";
        return false;
    }

    err_blob.Reset();
    hr = shader_cache().compile(translated.ps_hlsl.data(), translated.ps_hlsl.size(), "main", "ps_5_0",
                                compile_flags, entry.ps_bytecode, err_blob);
    if (FAILED(hr)) {
        std::cerr << "[D3D12] PS compile failed for program " << prog_id << ": "
                  << (err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "unknown") << "\n";
        return false;
    }

    entry.valid = true;
    auto& slot = g_d3d.programs[prog_id];
    slot = std::move(entry);
    if (prog_id < kDenseIdLimit) {
        if (prog_id >= g_d3d.prog_ptrs.size()) g_d3d.prog_ptrs.resize(static_cast<size_t>(prog_id) + 32u, nullptr);
        g_d3d.prog_ptrs[prog_id] = &slot;
    }
    if (g_d3d.cached_prog_id == prog_id) {
        g_d3d.cached_prog_id = 0;
        g_d3d.cached_prog_entry = nullptr;
    }
    if (g_d3d.cached_cb_prog_id == prog_id) {
        g_d3d.cached_cb_prog_id = 0;
        g_d3d.cached_cb_addr = 0;
    }
    invalidate_program_caches(prog_id);
    return true;
}

void unregister_d3d12_program(uint32_t prog_id) {
    if (g_d3d.cached_prog_id == prog_id) {
        g_d3d.cached_prog_id = 0;
        g_d3d.cached_prog_entry = nullptr;
    }
    if (g_d3d.cached_cb_prog_id == prog_id) {
        g_d3d.cached_cb_prog_id = 0;
        g_d3d.cached_cb_addr = 0;
    }
    invalidate_program_caches(prog_id);
    if (prog_id < g_d3d.prog_ptrs.size()) {
        g_d3d.prog_ptrs[prog_id] = nullptr;
    }
    g_d3d.programs.erase(prog_id);
}

namespace {

// Allocate/resize GPU Texture2D resource & CPU SRV descriptor if dimensions/depth/mips changed.
bool prepare_d3d12_texture_entry(uint32_t tex_id, uint32_t width, uint32_t height,
                                 bool is_depth_fmt, uint32_t mip_levels, D3D12TextureEntry*& out_tex) {
    auto& tex = g_d3d.textures[tex_id];
    // A synchronous upload supersedes any decode still in flight for this texture.
    tex.async_job.reset();
    if (!ensure_cpu_srv_slot(tex)) return false;
    if (is_depth_fmt) mip_levels = 1;
    mip_levels = std::max(1u, mip_levels);

    const bool need_realloc = (!tex.resource || tex.width != width || tex.height != height ||
                               tex.is_depth != is_depth_fmt || tex.mip_levels != mip_levels);
    if (need_realloc) {
        retire_texture_resource(tex);
        tex.width = width;
        tex.height = height;
        tex.mip_levels = mip_levels;
        tex.is_depth = is_depth_fmt;
        tex.in_srv_state = false;
        tex.in_dsv_state = false;

        if (!is_depth_fmt) {
            tex.resource = acquire_color_texture(width, height, mip_levels, tex.in_srv_state);
            if (!tex.resource) {
                std::cerr << "[D3D12] Texture2D allocation failed (" << width << "x" << height << ").\n";
                return false;
            }
            create_texture_srv(tex);
            out_tex = &tex;
            return true;
        }

        D3D12_HEAP_PROPERTIES heap_props{};
        heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = is_depth_fmt ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        if (is_depth_fmt) {
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        }

        D3D12_CLEAR_VALUE clear_val{};
        clear_val.Format = DXGI_FORMAT_D32_FLOAT;
        clear_val.DepthStencil.Depth = 1.0f;
        clear_val.DepthStencil.Stencil = 0;

        HRESULT hr = g_d3d.device->CreateCommittedResource(
            &heap_props, D3D12_HEAP_FLAG_NONE, &desc,
            is_depth_fmt ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_DEST,
            is_depth_fmt ? &clear_val : nullptr,
            IID_PPV_ARGS(&tex.resource));
        if (FAILED(hr)) {
            log_hresult_failure("CreateCommittedResource (Texture2D)", hr);
            return false;
        }
        if (is_depth_fmt) {
            std::cout << "[D3D12] Depth texture " << tex_id << ": " << width << "x" << height << "\n";
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = is_depth_fmt ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv_desc.Texture2D.MipLevels = 1;
        g_d3d.device->CreateShaderResourceView(tex.resource.Get(), &srv_desc, cpu_srv_handle(tex.cpu_slot));
        tex.srv_gen = ++g_d3d.next_srv_gen;
        if (tex.srv_gen == 0) tex.srv_gen = ++g_d3d.next_srv_gen;

        if (is_depth_fmt) {
            if (tex.dsv_slot == 0 && g_d3d.next_dsv_slot < kMaxDsvDescriptors) {
                tex.dsv_slot = g_d3d.next_dsv_slot++;
            }
            if (tex.dsv_slot != 0) {
                D3D12_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
                dsv_desc.Format = DXGI_FORMAT_D32_FLOAT;
                dsv_desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
                g_d3d.device->CreateDepthStencilView(tex.resource.Get(), &dsv_desc, dsv_handle(tex.dsv_slot));
            }
            tex.in_srv_state = true;
            tex.pending_upload = false;
            out_tex = &tex;
            return false;
        }
    } else if (is_depth_fmt) {
        out_tex = &tex;
        return false;
    }

    out_tex = &tex;
    return true;
}

} // namespace

void upload_d3d12_texture(uint32_t tex_id, uint32_t width, uint32_t height,
                          uint32_t format, uint32_t type, const void* pixels, bool want_mips) {
    if (!g_d3d.initialized || tex_id == 0 || width == 0 || height == 0) return;
    TmpScopedNsTimer tx_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_tex_ns);

    const bool is_depth_fmt = (format == 0x1902 || format == 0x81A5 || format == 0x81A6 ||
                               format == 0x81A7 || format == 0x88F0);
    // No pixels: a render target or a texture filled later by sub-uploads, never mipmapped.
    const uint32_t mips = (want_mips && pixels && !is_depth_fmt) ? lcs::graphics::mip_level_count(width, height) : 1u;
    D3D12TextureEntry* tex = nullptr;
    if (!prepare_d3d12_texture_entry(tex_id, width, height, is_depth_fmt, mips, tex) || !tex) return;

    tex->rgba_staging = unpack_pixels_to_rgba8(width, height, format, type, pixels);
    if (mips > 1) lcs::graphics::build_mip_chain(tex->rgba_staging, width, height);
    tex->rgba_shared.reset();
    tex->full_upload = true;
    if (!tex->pending_upload) {
        tex->pending_upload = true;
        g_d3d.pending_texture_uploads.push_back(tex_id);
    }
}

void upload_d3d12_texture_rgba8(uint32_t tex_id, uint32_t width, uint32_t height,
                                std::vector<uint8_t>&& rgba_pixels, uint32_t mip_levels) {
    if (!g_d3d.initialized || tex_id == 0 || width == 0 || height == 0) return;
    TmpScopedNsTimer tx_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_tex_ns);

    D3D12TextureEntry* tex = nullptr;
    if (!prepare_d3d12_texture_entry(tex_id, width, height, false, mip_levels, tex) || !tex) return;

    tex->rgba_staging = std::move(rgba_pixels);
    tex->rgba_shared.reset();
    tex->full_upload = true;
    if (!tex->pending_upload) {
        tex->pending_upload = true;
        g_d3d.pending_texture_uploads.push_back(tex_id);
    }
}

void upload_d3d12_texture_async(uint32_t tex_id, std::shared_ptr<lcs::graphics::TextureJob> job) {
    if (!g_d3d.initialized || tex_id == 0 || !job) return;
    auto& tex = g_d3d.textures[tex_id];
    if (!ensure_cpu_srv_slot(tex)) return;
    // Until the job is attached the texture keeps its previous contents (if any); a draw
    // that samples it first completes the job (lookup_tex_ready).
    const bool was_listed = static_cast<bool>(tex.async_job);
    tex.async_job = std::move(job);
    if (!was_listed) g_d3d.async_textures.push_back(tex_id);
}

void update_d3d12_texture_sub(uint32_t tex_id, int32_t xoffset, int32_t yoffset,
                              uint32_t width, uint32_t height,
                              uint32_t format, uint32_t type, const void* pixels) {
    if (!g_d3d.initialized || tex_id == 0 || width == 0 || height == 0 || !pixels) return;
    auto it = g_d3d.textures.find(tex_id);
    if (it == g_d3d.textures.end() || !it->second.resource) return;

    auto& tex = it->second;
    // The sub-rectangle applies on top of a full image whose decode may still be in flight.
    if (tex.async_job) {
        lcs::graphics::TexturePipeline::instance().complete(*tex.async_job);
        attach_async_texture(tex_id, tex);
    }
    // If a sub-upload arrives while a previous upload is pending, flush first to preserve order.
    if (tex.pending_upload && g_d3d.frame_recording) {
        flush_pending_texture_uploads();
    }
    tex.rgba_staging = unpack_pixels_to_rgba8(width, height, format, type, pixels);
    tex.rgba_shared.reset();
    // Replacing the whole top level of a mipmapped texture (recycled texture names): rebuild the
    // chain so the smaller levels do not keep the previous image.
    if (tex.mip_levels > 1 && xoffset == 0 && yoffset == 0 && width == tex.width && height == tex.height) {
        lcs::graphics::build_mip_chain(tex.rgba_staging, width, height);
        tex.full_upload = true;
        if (!tex.pending_upload) {
            tex.pending_upload = true;
            g_d3d.pending_texture_uploads.push_back(tex_id);
        }
        return;
    }
    tex.full_upload = false;
    tex.sub_x = xoffset;
    tex.sub_y = yoffset;
    tex.sub_w = width;
    tex.sub_h = height;
    if (!tex.pending_upload) {
        tex.pending_upload = true;
        g_d3d.pending_texture_uploads.push_back(tex_id);
    }
}

void delete_d3d12_texture(uint32_t tex_id) {
    if (tex_id == 0) return;
    if (tex_id < kStochasticIdLimit) g_stochastic_ids[tex_id].store(0, std::memory_order_relaxed);
    auto it = g_d3d.textures.find(tex_id);
    if (it == g_d3d.textures.end()) return;
    retire_texture_resource(it->second);
    if (it->second.cpu_slot != 0) {
        g_d3d.retired_srv_slots[g_d3d.frame_index].push_back(it->second.cpu_slot);
    }
    if (tex_id < g_d3d.tex_ptrs.size()) {
        g_d3d.tex_ptrs[tex_id] = nullptr;
    }
    g_d3d.textures.erase(it);
}

void set_d3d12_texture_param(uint32_t tex_id, uint32_t pname, int32_t param) {
    if (tex_id == 0) return;
    // Create entry if glTexParameteri is called before glTexImage2D so wrap modes persist across upload.
    auto& tex = g_d3d.textures[tex_id];
    // LCS_DIAG_WRAP=1: each texture's wrap mode changes (match ids with LCS_DIAG_TEXNAMES' gl=)
    static const bool s_diag_wrap = std::getenv("LCS_DIAG_WRAP") != nullptr;
    if (s_diag_wrap && (pname == 0x2802 || pname == 0x2803)) {
        const uint32_t prev = (pname == 0x2802) ? tex.wrap_s : tex.wrap_t;
        if (prev != static_cast<uint32_t>(param)) {
            std::cout << "[TexWrap] gl=" << tex_id << (pname == 0x2802 ? " S=" : " T=") << std::hex << param
                      << std::dec << "\n";
        }
    }
    if (pname == 0x2802) { // GL_TEXTURE_WRAP_S
        tex.wrap_s = static_cast<uint32_t>(param);
    } else if (pname == 0x2803) { // GL_TEXTURE_WRAP_T
        tex.wrap_t = static_cast<uint32_t>(param);
    } else if (pname == 0x2800) { // GL_TEXTURE_MAG_FILTER
        // Mag filter doesn't affect sampler selection
    } else if (pname == 0x2801) { // GL_TEXTURE_MIN_FILTER
        // Min filter doesn't affect sampler selection
    }
}

struct ResolvedTopo {
    D3D12_PRIMITIVE_TOPOLOGY_TYPE type;
    D3D_PRIMITIVE_TOPOLOGY d3d;
    bool expand_fan;
};

ResolvedTopo resolve_topology(uint32_t gl_mode) {
    switch (gl_mode) {
        case 0:  return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT,    D3D_PRIMITIVE_TOPOLOGY_POINTLIST,    false};
        case 1:  return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE,     D3D_PRIMITIVE_TOPOLOGY_LINELIST,     false};
        case 3:  return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE,     D3D_PRIMITIVE_TOPOLOGY_LINESTRIP,    false};
        case 5:  return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,false};
        case 6:  return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, true};
        case 4:
        default: return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, false};
    }
}

inline D3D12TextureEntry* lookup_tex_fast(uint32_t tex_id) {
    if (tex_id < g_d3d.tex_ptrs.size()) {
        if (D3D12TextureEntry* p = g_d3d.tex_ptrs[tex_id]) return p;
    }
    auto it = g_d3d.textures.find(tex_id);
    if (it == g_d3d.textures.end()) return nullptr;
    if (tex_id < kDenseIdLimit) {
        if (tex_id >= g_d3d.tex_ptrs.size()) g_d3d.tex_ptrs.resize(static_cast<size_t>(tex_id) + 128u, nullptr);
        g_d3d.tex_ptrs[tex_id] = &it->second;
    }
    return &it->second;
}

// Lookup for sampling: completes a pending decode/upload first.
inline D3D12TextureEntry* lookup_tex_ready(uint32_t tex_id) {
    D3D12TextureEntry* tex = lookup_tex_fast(tex_id);
    if (tex && (tex->async_job || tex->pending_upload)) {
        prepare_texture_for_draw(tex_id, *tex);
    }
    return tex;
}

const D3D12ProgramEntry* find_program_fast(uint32_t prog_id) {
    if (prog_id == g_d3d.cached_prog_id && g_d3d.cached_prog_entry && g_d3d.cached_prog_entry->valid) {
        return g_d3d.cached_prog_entry;
    }
    D3D12ProgramEntry* p = (prog_id < g_d3d.prog_ptrs.size()) ? g_d3d.prog_ptrs[prog_id] : nullptr;
    if (!p) {
        auto pit = g_d3d.programs.find(prog_id);
        if (pit == g_d3d.programs.end()) return nullptr;
        p = &pit->second;
        if (prog_id < kDenseIdLimit) {
            if (prog_id >= g_d3d.prog_ptrs.size()) g_d3d.prog_ptrs.resize(static_cast<size_t>(prog_id) + 32u, nullptr);
            g_d3d.prog_ptrs[prog_id] = p;
        }
    }
    if (!p->valid) return nullptr;
    g_d3d.cached_prog_id = prog_id;
    g_d3d.cached_prog_entry = p;
    return p;
}

bool check_fbo_depth_ready() {
    if (g_d3d.bound_fbo == 0) return true;
    if (g_d3d.fbo_depth_tex_id == 0) return false;
    D3D12TextureEntry* dit = lookup_tex_fast(g_d3d.fbo_depth_tex_id);
    return (dit && dit->is_depth && dit->dsv_slot != 0);
}

uint8_t target_samples() {
    return (g_d3d.scene_open && g_d3d.bound_fbo == 0) ? static_cast<uint8_t>(g_d3d.scene.samples) : uint8_t{1};
}

PSOKey build_pso_key(uint32_t prog_id, const D3D12RenderState& state,
                     D3D12_PRIMITIVE_TOPOLOGY_TYPE topo_type) {
    PSOKey pso_key{};
    pso_key.prog_id = prog_id;
    pso_key.depth_only_fbo = (g_d3d.bound_fbo != 0) ? 1 : 0;
    pso_key.samples = target_samples();
    pso_key.blend_enabled = state.blend_enabled ? 1 : 0;
    pso_key.depth_test = state.depth_test ? 1 : 0;
    pso_key.depth_write = state.depth_write ? 1 : 0;
    pso_key.stencil_enable = state.stencil_enable ? 1 : 0;
    pso_key.cull_enabled = state.cull_enabled ? 1 : 0;
    pso_key.color_mask = state.color_mask;
    pso_key.topology_type = static_cast<uint8_t>(topo_type);
    pso_key.blend_src_rgb = state.blend_src_rgb;
    pso_key.blend_dst_rgb = state.blend_dst_rgb;
    pso_key.blend_src_alpha = state.blend_src_alpha;
    pso_key.blend_dst_alpha = state.blend_dst_alpha;
    pso_key.blend_eq_rgb = state.blend_eq_rgb;
    pso_key.blend_eq_alpha = state.blend_eq_alpha;
    pso_key.depth_func = state.depth_func;
    if (state.stencil_enable) {
        pso_key.stencil_read_mask = state.stencil_read_mask;
        pso_key.stencil_write_mask = state.stencil_write_mask;
        pso_key.stencil_func = state.stencil_func;
        pso_key.stencil_sfail = state.stencil_sfail;
        pso_key.stencil_zfail = state.stencil_zfail;
        pso_key.stencil_zpass = state.stencil_zpass;
    }
    pso_key.cull_mode = state.cull_mode;
    pso_key.front_face = state.front_face;
    if (state.polygon_offset_fill && pso_key.depth_only_fbo == 0) {
        pso_key.polygon_offset_fill = 1;
        const float units = std::isfinite(state.polygon_offset_units)
            ? std::clamp(state.polygon_offset_units, -100000.0f, 100000.0f) : 0.0f;
        pso_key.polygon_offset_units = static_cast<int32_t>(std::lround(units));
        const float factor = (std::isfinite(state.polygon_offset_factor) && state.polygon_offset_factor != 0.0f)
            ? state.polygon_offset_factor : 0.0f;
        std::memcpy(&pso_key.polygon_offset_factor_bits, &factor, sizeof(float));
    }
    return pso_key;
}

uint32_t stochastic_mask_for(const uint32_t bound_textures[8]) {
    const int mode = g_stochastic_mode.load(std::memory_order_relaxed);
    if (mode <= 0) return 0;
    uint32_t mask = 0;
    for (uint32_t i = 0; i < 2; ++i) {
        const uint32_t id = bound_textures[i];
        if (id != 0 && id < kStochasticIdLimit && g_stochastic_ids[id].load(std::memory_order_relaxed)) {
            mask |= 1u << i;
        }
    }
    if (mask != 0 && mode == 2) mask |= 4u;
    return mask;
}

bool resolve_srv_table(const uint32_t bound_textures[8],
                       uint32_t& out_dst_slot,
                       uint32_t& out_sampler_table) {
    g_d3d.draw_sto_mask = stochastic_mask_for(bound_textures);
    // The sampler table follows the first bound texture: its wrap modes, and the anisotropic set
    // when it is mipmapped (non-mipmapped textures, render targets and UI keep trilinear).
    const uint32_t aniso_off = kSamplerTablesPerSet * g_aniso_sampler_set.load(std::memory_order_relaxed) +
                               (draws_to_scene() && g_d3d.scene.upscaler ? kSamplerTablesPerSet * kSamplerSets : 0u);
    auto table_for = [aniso_off](const D3D12TextureEntry& t) -> uint32_t {
        auto addr_mode_idx = [](uint32_t wrap) -> uint32_t {
            if (wrap == 0x812F || wrap == 0x2900) return 1u; // GL_CLAMP_TO_EDGE / GL_CLAMP
            if (wrap == 0x8370) return 2u;                   // GL_MIRRORED_REPEAT
            return 0u;                                       // GL_REPEAT
        };
        return addr_mode_idx(t.wrap_s) * 3u + addr_mode_idx(t.wrap_t) + (t.mip_levels > 1 ? aniso_off : 0u);
    };
    const bool only_two = ((bound_textures[2] | bound_textures[3] | bound_textures[4] |
                            bound_textures[5] | bound_textures[6] | bound_textures[7]) == 0);
    if (only_two) {
        D3D12TextureEntry* t0 = (bound_textures[0] != 0) ? lookup_tex_ready(bound_textures[0]) : nullptr;
        D3D12TextureEntry* t1 = (bound_textures[1] != 0) ? lookup_tex_ready(bound_textures[1]) : nullptr;
        uint32_t c0 = 0, g0 = 0, c1 = 0, g1 = 0;
        uint32_t sampler_table = 0;
        if (t0) {
            sampler_table = table_for(*t0);
            if (t0->resource && t0->in_srv_state) { c0 = t0->cpu_slot; g0 = t0->srv_gen; }
        } else if (t1) {
            sampler_table = table_for(*t1);
        }
        if (t1 && t1->resource && t1->in_srv_state) {
            c1 = t1->cpu_slot; g1 = t1->srv_gen;
        }
        const uint64_t fkey = (uint64_t(c0 & 0xFFFFu)) |
                              (uint64_t(g0 & 0xFFFFu) << 16) |
                              (uint64_t(c1 & 0xFFFFu) << 32) |
                              (uint64_t(g1 & 0xFFFFu) << 48);
        const size_t hidx = (fkey * 11400714819323198485ULL) >> 54;
        const auto& ce = g_d3d.srv2_cache[hidx];
        if (ce.valid && ce.key == fkey && g0 < 0x10000u && g1 < 0x10000u) {
            out_dst_slot = ce.dst_slot;
            out_sampler_table = sampler_table;
            return true;
        }
        D3D12State::SrvTableKey srv_key{};
        srv_key.slots[0] = c0; srv_key.gens[0] = g0;
        srv_key.slots[1] = c1; srv_key.gens[1] = g1;
        out_sampler_table = sampler_table;
        if (auto cit = g_d3d.srv_table_cache.find(srv_key); cit != g_d3d.srv_table_cache.end()) {
            out_dst_slot = cit->second;
            if (g0 < 0x10000u && g1 < 0x10000u) {
                g_d3d.srv2_cache[hidx] = {fkey, sampler_table, cit->second, true};
            }
            return true;
        }
    }
    D3D12State::SrvTableKey srv_key{};
    uint32_t sampler_table = 0;
    bool have_sampler = false;
    for (uint32_t i = 0; i < kMaxSamplers; i++) {
        uint32_t tid = bound_textures[i];
        uint32_t cslot = 0;
        uint32_t sgen = 0;
        if (tid != 0) {
            if (D3D12TextureEntry* tit = lookup_tex_ready(tid)) {
                if (!have_sampler) {
                    sampler_table = table_for(*tit);
                    have_sampler = true;
                }
                if (tit->resource && tit->in_srv_state) {
                    cslot = tit->cpu_slot;
                    sgen = tit->srv_gen;
                }
            }
        }
        srv_key.slots[i] = cslot;
        srv_key.gens[i] = sgen;
    }
    out_sampler_table = sampler_table;

    if (auto cit = g_d3d.srv_table_cache.find(srv_key); cit != g_d3d.srv_table_cache.end()) {
        out_dst_slot = cit->second;
        return true;
    }

    uint32_t dst_slot = 0;
    bool cache_persistent = false;
    if (g_d3d.persistent_srv_cursor + kMaxSamplers <= kPersistentSrvSlots) {
        dst_slot = g_d3d.persistent_srv_cursor;
        g_d3d.persistent_srv_cursor += kMaxSamplers;
        cache_persistent = true;
    } else {
        g_d3d.need_persistent_srv_gc = true;
        uint32_t& srv_cursor = g_d3d.srv_cursors[g_d3d.frame_index];
        if (srv_cursor + kMaxSamplers > kSrvPerFrame) {
            split_command_list_and_wait();
        }
        if (g_d3d.srv_cursors[g_d3d.frame_index] + kMaxSamplers > kSrvPerFrame) return false;
        dst_slot = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + g_d3d.srv_cursors[g_d3d.frame_index];
        g_d3d.srv_cursors[g_d3d.frame_index] += kMaxSamplers;
    }

    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, kMaxSamplers> src_handles;
    std::array<UINT, kMaxSamplers> src_sizes;
    for (uint32_t i = 0; i < kMaxSamplers; i++) {
        src_handles[i] = cpu_srv_handle(srv_key.slots[i]);
        src_sizes[i] = 1;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE dst_range_start = gpu_srv_cpu_handle(dst_slot);
    UINT dst_range_size = kMaxSamplers;
    g_d3d.device->CopyDescriptors(
        1, &dst_range_start, &dst_range_size,
        kMaxSamplers, src_handles.data(), src_sizes.data(),
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (cache_persistent) {
        g_d3d.srv_table_cache.emplace(srv_key, dst_slot);
    }
    out_dst_slot = dst_slot;
    return true;
}

void bind_draw_pipeline_state(ID3D12PipelineState* pso,
                              const D3D12RenderState& state,
                              D3D_PRIMITIVE_TOPOLOGY d3d_topo,
                              D3D12_GPU_VIRTUAL_ADDRESS cb_addr,
                              uint32_t srv_slot,
                              uint32_t sampler_table) {
    const D3D12_VIEWPORT& eff_vp = g_d3d.current_viewport;
    if (!g_d3d.cached_vp_valid ||
        g_d3d.cached_vp.TopLeftX != eff_vp.TopLeftX ||
        g_d3d.cached_vp.TopLeftY != eff_vp.TopLeftY ||
        g_d3d.cached_vp.Width    != eff_vp.Width    ||
        g_d3d.cached_vp.Height   != eff_vp.Height   ||
        g_d3d.cached_vp.MinDepth != eff_vp.MinDepth ||
        g_d3d.cached_vp.MaxDepth != eff_vp.MaxDepth) {
        emit_viewport(eff_vp);
    }
    const D3D12_RECT eff_scissor = state.scissor_enabled
        ? g_d3d.current_scissor
        : D3D12_RECT{0, 0, static_cast<LONG>(active_target_width()), static_cast<LONG>(active_target_height())};
    if (!g_d3d.cached_scissor_valid ||
        g_d3d.cached_scissor.left   != eff_scissor.left   ||
        g_d3d.cached_scissor.top    != eff_scissor.top    ||
        g_d3d.cached_scissor.right  != eff_scissor.right  ||
        g_d3d.cached_scissor.bottom != eff_scissor.bottom) {
        emit_scissor(eff_scissor);
    }
    if (g_d3d.cached_pso != pso) {
        g_d3d.command_list->SetPipelineState(pso);
        g_d3d.cached_pso = pso;
    }
    if (state.stencil_enable && (!g_d3d.cached_stencil_valid || g_d3d.cached_stencil_ref != state.stencil_ref)) {
        g_d3d.command_list->OMSetStencilRef(state.stencil_ref);
        g_d3d.cached_stencil_ref = state.stencil_ref;
        g_d3d.cached_stencil_valid = true;
    }
    if (g_d3d.cached_topo != d3d_topo) {
        g_d3d.command_list->IASetPrimitiveTopology(d3d_topo);
        g_d3d.cached_topo = d3d_topo;
    }
    if (g_d3d.cached_bound_cb_addr != cb_addr) {
        g_d3d.command_list->SetGraphicsRootConstantBufferView(0, cb_addr);
        g_d3d.cached_bound_cb_addr = cb_addr;
    }
    const D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu = gpu_srv_gpu_handle(srv_slot);
    if (g_d3d.cached_srv_gpu_ptr != srv_gpu.ptr) {
        g_d3d.command_list->SetGraphicsRootDescriptorTable(1, srv_gpu);
        g_d3d.cached_srv_gpu_ptr = srv_gpu.ptr;
    }
    if (g_d3d.cached_grade_dirty) {
        const float grade_consts[4] = {
            g_d3d.color_grade_brightness,
            g_d3d.color_grade_contrast,
            g_d3d.color_grade_saturation,
            static_cast<float>(g_d3d.draw_sto_mask)
        };
        g_d3d.command_list->SetGraphicsRoot32BitConstants(3, 4, grade_consts, 0);
        g_d3d.cached_grade_dirty = false;
        g_d3d.cached_sto_mask = g_d3d.draw_sto_mask;
    } else if (g_d3d.cached_sto_mask != g_d3d.draw_sto_mask) {
        const float sto = static_cast<float>(g_d3d.draw_sto_mask);
        uint32_t bits = 0;
        std::memcpy(&bits, &sto, sizeof(bits));
        g_d3d.command_list->SetGraphicsRoot32BitConstant(3, bits, 3);
        g_d3d.cached_sto_mask = g_d3d.draw_sto_mask;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE sampler_gpu = g_d3d.sampler_heap->GetGPUDescriptorHandleForHeapStart();
    sampler_gpu.ptr += static_cast<SIZE_T>(sampler_table) * 8 * g_d3d.sampler_descriptor_size;
    if (g_d3d.cached_sampler_gpu_ptr != sampler_gpu.ptr) {
        g_d3d.command_list->SetGraphicsRootDescriptorTable(2, sampler_gpu);
        g_d3d.cached_sampler_gpu_ptr = sampler_gpu.ptr;
    }
}

bool ensure_raw_gpu_buffer(uint32_t buf_id,
                           uint64_t ver,
                           uint32_t mutations,
                           const uint8_t* data,
                           size_t size,
                           D3D12_GPU_VIRTUAL_ADDRESS& out_va,
                           uint32_t& out_static_chunk) {
    // an id beyond the table isn't cached: the caller uploads it with the frame's data, as for an uncached buffer
    if (buf_id == 0 || buf_id >= kDenseIdLimit || !data || size == 0) return false;
    if (buf_id >= g_d3d.raw_gpu_bufs.size()) {
        g_d3d.raw_gpu_bufs.resize(static_cast<size_t>(buf_id) + 128u);
    }
    auto& entry = g_d3d.raw_gpu_bufs[buf_id];
    if (entry.version == ver && ver != 0) {
        if (entry.static_gpu_va != 0 && entry.static_size >= size) {
            out_va = entry.static_gpu_va;
            out_static_chunk = entry.chunk_idx;
            return true;
        }
        if (entry.dyn_gpu_va != 0 && entry.dyn_frame_seq == g_d3d.frame_seq && entry.dyn_size >= size) {
            out_va = entry.dyn_gpu_va;
            out_static_chunk = UINT32_MAX;
            return true;
        }
    }

    // Buffers that change stay with the frame's uploads; one that only found the pool full tries again when
    // something was given back.
    const bool refused = entry.refused_at != 0 && entry.version == ver;
    const bool want_static = (mutations <= 4 &&
                              (entry.dyn_gpu_va == 0 || (refused && entry.refused_at != g_d3d.static_vram_releases)) &&
                              (entry.static_gpu_va == 0 || mutations <= 2) &&
                              size <= kStaticVramChunkBytes);
    if (entry.static_gpu_va != 0) {
        retire_static_range(entry.chunk_idx, entry.static_gpu_va, entry.static_size);
        entry.static_gpu_va = 0;
        entry.static_size = 0;
    }
    if (!refused) entry.refused_at = 0;
    if (want_static) {
        uint32_t chunk_idx = UINT32_MAX;
        D3D12_GPU_VIRTUAL_ADDRESS gpu_va = 0;
        if (upload_to_static_vram_pool(data, size, 16, chunk_idx, gpu_va)) {
            entry.version = ver;
            entry.chunk_idx = chunk_idx;
            entry.static_gpu_va = gpu_va;
            entry.static_size = size;
            entry.dyn_gpu_va = 0;
            entry.dyn_frame_seq = 0;
            entry.dyn_size = 0;
            entry.refused_at = 0;
            out_va = gpu_va;
            out_static_chunk = chunk_idx;
            return true;
        }
        entry.refused_at = g_d3d.static_vram_releases;
    }

    UploadAllocation ua{};
    if (!alloc_frame_upload(size, 16, ua)) return false;
    {
        TmpScopedNsTimer up_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_buf_up_ns);
        std::memcpy(ua.cpu_ptr, data, size);
        g_d3d.tmp_buf_up_bytes += size;
    }
    entry.version = ver;
    entry.chunk_idx = UINT32_MAX;
    entry.static_gpu_va = 0;
    entry.static_size = 0;
    entry.dyn_frame_seq = g_d3d.frame_seq;
    entry.dyn_gpu_va = ua.gpu_addr;
    entry.dyn_size = size;
    out_va = ua.gpu_addr;
    out_static_chunk = UINT32_MAX;
    return true;
}

inline void mix_fnv64(uint64_t& h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
}

void draw_d3d12(uint32_t prog_id,
                const D3D12RenderState& state,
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
                const D3D12VertexAttrDraw attribs[16]) {
    if (g_d3d.tmp_audit_enabled) ++g_d3d.tmp_draws;
    TmpScopedNsTimer draw_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_draw_ns);
    if (!g_d3d.initialized || count == 0) return;
    const D3D12ProgramEntry* prog_ptr = find_program_fast(prog_id);
    if (!prog_ptr) return;
    const D3D12ProgramEntry& prog = *prog_ptr;

    if (!g_d3d.frame_recording) begin_d3d12_frame();
    if (!g_d3d.frame_recording) return;
    flush_pending_texture_uploads();
    if (!check_fbo_depth_ready()) return;

    const ResolvedTopo topo = resolve_topology(gl_mode);

    PSOKey pso_key = build_pso_key(prog_id, state, topo.type);
    ID3D12PipelineState* pso = (g_d3d.last_pso_key_valid && pso_key == g_d3d.last_pso_key && g_d3d.cached_pso)
        ? g_d3d.cached_pso
        : get_or_create_pso(pso_key, prog);
    if (!pso) return;

    uint32_t min_vertex_index = indexed ? UINT32_MAX : first_vertex;
    uint32_t max_vertex_index = 0;
    const bool use_index_buffer = indexed || topo.expand_fan;
    g_d3d.scratch_indices.clear();

    if (indexed) {
        if (!index_ptr) return;
        const uint8_t* raw = static_cast<const uint8_t*>(index_ptr);
        const size_t idx_bytes = (index_type == 0x1405) ? 4 : (index_type == 0x1401 ? 1 : 2);
        if (index_available_bytes > 0 && static_cast<size_t>(count) * idx_bytes > index_available_bytes) {
            count = static_cast<uint32_t>(index_available_bytes / idx_bytes);
            if (count == 0) return;
        }
        auto read_idx = [&](uint32_t i) -> uint32_t {
            if (index_type == 0x1405) { uint32_t v = 0; std::memcpy(&v, raw + i * 4, 4); return v; }
            if (index_type == 0x1401) return raw[i];
            uint16_t v = 0; std::memcpy(&v, raw + i * 2, 2); return v;
        };

        if (topo.expand_fan && count >= 3) {
            uint32_t i0 = read_idx(0);
            min_vertex_index = i0;
            max_vertex_index = i0;
            for (uint32_t i = 1; i + 1 < count; i++) {
                uint32_t i1 = read_idx(i);
                uint32_t i2 = read_idx(i + 1);
                min_vertex_index = std::min({min_vertex_index, i1, i2});
                max_vertex_index = std::max({max_vertex_index, i1, i2});
                g_d3d.scratch_indices.push_back(i0);
                g_d3d.scratch_indices.push_back(i1);
                g_d3d.scratch_indices.push_back(i2);
            }
        } else {
            g_d3d.scratch_indices.resize(count);
            uint32_t* dst_idx = g_d3d.scratch_indices.data();
            if (index_type == 0x1403) {
                const auto* src16 = reinterpret_cast<const uint16_t*>(raw);
                for (uint32_t i = 0; i < count; i++) {
                    const uint32_t idx = src16[i];
                    dst_idx[i] = idx;
                    if (idx < min_vertex_index) min_vertex_index = idx;
                    if (idx > max_vertex_index) max_vertex_index = idx;
                }
            } else {
                for (uint32_t i = 0; i < count; i++) {
                    const uint32_t idx = read_idx(i);
                    dst_idx[i] = idx;
                    if (idx < min_vertex_index) min_vertex_index = idx;
                    if (idx > max_vertex_index) max_vertex_index = idx;
                }
            }
        }
        if (min_vertex_index == UINT32_MAX) {
            min_vertex_index = 0;
        } else if (min_vertex_index > 0) {
            uint32_t* dst_idx = g_d3d.scratch_indices.data();
            const size_t n_idx = g_d3d.scratch_indices.size();
            for (size_t i = 0; i < n_idx; i++) dst_idx[i] -= min_vertex_index;
        }
    } else if (topo.expand_fan && count >= 3) {
        max_vertex_index = first_vertex + count - 1;
        for (uint32_t i = 1; i + 1 < count; i++) {
            g_d3d.scratch_indices.push_back(0);
            g_d3d.scratch_indices.push_back(i);
            g_d3d.scratch_indices.push_back(i + 1);
        }
    } else {
        max_vertex_index = first_vertex + count - 1;
    }

    if (use_index_buffer && g_d3d.scratch_indices.empty()) return;

    const uint32_t vert_start = min_vertex_index;
    const uint32_t vert_count = (max_vertex_index >= vert_start) ? (max_vertex_index - vert_start + 1) : 1;
    const uint32_t num_attrs = static_cast<uint32_t>(prog.attribs.size());
    const uint32_t stride_bytes = std::max(16u, num_attrs * 16u);
    const size_t vb_bytes = static_cast<size_t>(vert_count) * stride_bytes;
    const uint32_t cb_aligned = (std::max(16u, uniform_size) + 255u) & ~255u;
    const size_t ib_bytes = use_index_buffer ? (g_d3d.scratch_indices.size() * sizeof(uint32_t)) : 0;
    const size_t worst_case_bytes = vb_bytes + cb_aligned + ib_bytes + 512;

    if ((worst_case_bytes <= kUploadBytesPerFrame &&
         g_d3d.upload_cursors[g_d3d.frame_index] + worst_case_bytes > kUploadBytesPerFrame) ||
        (g_d3d.srv_cursors[g_d3d.frame_index] + kMaxSamplers > kSrvPerFrame)) {
        split_command_list_and_wait();
    }

    UploadAllocation vb_alloc;
    if (!alloc_upload_slice(vb_bytes, 16, vb_alloc)) return;
    if (num_attrs > 0) {
        const size_t total_floats = static_cast<size_t>(vert_count) * num_attrs * 4;
        g_d3d.scratch_verts.resize(total_floats);
        float* scratch_base = g_d3d.scratch_verts.data();
        const size_t v_stride_floats = static_cast<size_t>(num_attrs) * 4;
        static constexpr float kFallbackDef[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        for (uint32_t a = 0; a < num_attrs; a++) {
            int32_t loc = prog.attribs[a].location;
            float* col_dst = scratch_base + static_cast<size_t>(a) * 4;
            if (loc >= 0 && loc < 16 && (active_attrib_mask & (1u << loc))) {
                unpack_attrib_column(attribs[loc], vert_start, vert_count, col_dst, v_stride_floats);
            } else if (loc >= 0 && loc < 16) {
                fill_attrib_const(col_dst, vert_count, v_stride_floats, attribs[loc].default_val);
            } else {
                fill_attrib_const(col_dst, vert_count, v_stride_floats, kFallbackDef);
            }
        }
        std::memcpy(vb_alloc.cpu_ptr, scratch_base, vb_bytes);
    } else {
        std::memset(vb_alloc.cpu_ptr, 0, vb_bytes);
    }

    UploadAllocation cb_alloc;
    if (!alloc_upload_slice(cb_aligned, 256, cb_alloc)) return;
    if (uniform_data && uniform_size > 0) {
        std::memcpy(cb_alloc.cpu_ptr, uniform_data, uniform_size);
    } else {
        std::memset(cb_alloc.cpu_ptr, 0, cb_aligned);
    }
    g_d3d.cached_cb_prog_id = 0;
    g_d3d.cached_cb_addr = 0;

    UploadAllocation ib_alloc{};
    if (use_index_buffer) {
        if (!alloc_upload_slice(ib_bytes, 4, ib_alloc)) return;
        std::memcpy(ib_alloc.cpu_ptr, g_d3d.scratch_indices.data(), ib_bytes);
    }

    uint32_t dst_slot = 0;
    uint32_t sampler_table = 0;
    if (!resolve_srv_table(bound_textures, dst_slot, sampler_table)) return;

    bind_draw_pipeline_state(pso, state, topo.d3d, cb_alloc.gpu_addr, dst_slot, sampler_table);
    g_d3d.last_pso_key = pso_key;
    g_d3d.last_pso_key_valid = true;

    D3D12_VERTEX_BUFFER_VIEW vbv{vb_alloc.gpu_addr, vert_count * stride_bytes, stride_bytes};
    g_d3d.command_list->IASetVertexBuffers(0, 1, &vbv);
    g_d3d.cached_vb_count = 0;

    if (use_index_buffer) {
        if (g_d3d.cached_ib_va != ib_alloc.gpu_addr ||
            g_d3d.cached_ib_size != static_cast<UINT>(ib_bytes) ||
            g_d3d.cached_ib_fmt != DXGI_FORMAT_R32_UINT) {
            D3D12_INDEX_BUFFER_VIEW ibv{ib_alloc.gpu_addr, static_cast<UINT>(ib_bytes), DXGI_FORMAT_R32_UINT};
            g_d3d.command_list->IASetIndexBuffer(&ibv);
            g_d3d.cached_ib_va = ib_alloc.gpu_addr;
            g_d3d.cached_ib_size = static_cast<UINT>(ib_bytes);
            g_d3d.cached_ib_fmt = DXGI_FORMAT_R32_UINT;
        }
        g_d3d.command_list->DrawIndexedInstanced(
            static_cast<UINT>(g_d3d.scratch_indices.size()), 1, 0, 0, 0);
    } else {
        g_d3d.command_list->DrawInstanced(vert_count, 1, 0, 0);
    }
}

// What the upscaler has to know of a draw of the scene: the camera, and the mesh when it can move by itself.
static void observe_scene_draw(const D3D12ProgramEntry& prog, const uint8_t* uniforms, uint32_t bytes, const ResolvedTopo& topo,
                               bool native, const std::array<uint8_t, 8>& native_fmts, const D3D12_VERTEX_BUFFER_VIEW* vbvs,
                               const D3D12FastEboRef* ebo, D3D12_GPU_VIRTUAL_ADDRESS ebo_va, uint32_t index_type,
                               const D3D12FastAttrRef* attrs, uint32_t first_vertex, uint32_t count, uint32_t vert_start) {
    const fsr::ProgramInfo& info = prog.matrices;
    if (!g_d3d.scene_open) { // a menu until now: the next frame has a scene
        if (info.has_camera()) g_d3d.scene_expected = true;
        return;
    }
    uint64_t mesh = 0;
    if (info.mover()) {
        const D3D12FastAttrRef& position = attrs[info.position_at];
        mesh = fsr::mesh_name(position.vbo_id, position.pointer_offset, ebo ? ebo->ebo_id : 0, ebo ? ebo->index_byte_offset : first_vertex, count);
    }
    const std::array<float, 4> viewport = scaled_viewport(g_d3d.current_viewport);
    MoverDraw m;
    m.index = g_fsr.motion.draw(info, uniforms, bytes, viewport.data(), mesh);
    if (m.index == fsr::SceneMotion::kNotAMover || topo.type != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE) return;
    m.skinned = info.skinned();
    const int32_t locations[3] = {info.position_at, info.bones_at, info.weights_at};
    for (uint32_t i = 0; i < (m.skinned ? 3u : 1u); ++i) {
        uint32_t a = 0;
        while (a < prog.attribs.size() && prog.attribs[a].location != locations[i]) ++a;
        if (a == prog.attribs.size()) return;
        if (native) {
            m.formats[i] = static_cast<DXGI_FORMAT>(native_fmts[a]);
            m.vertices[i] = vbvs[a];
        } else { // converted: four floats for every attribute, one after the other
            m.formats[i] = DXGI_FORMAT_R32G32B32A32_FLOAT;
            m.vertices[i] = vbvs[0];
            m.vertices[i].BufferLocation += a * 16u;
            m.vertices[i].SizeInBytes -= a * 16u;
        }
    }
    m.topology = topo.d3d;
    m.count = count;
    m.first = native ? first_vertex : 0;
    if (ebo) {
        const bool wide = index_type == 0x1405;
        m.indices = {ebo_va, static_cast<UINT>(ebo->ebo_size), wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT};
        m.first = static_cast<uint32_t>(ebo->index_byte_offset / (wide ? 4u : 2u));
        m.base_vertex = native ? 0 : -static_cast<int32_t>(vert_start);
    }
    m.frame_seq = g_d3d.frame_seq;
    g_fsr.movers.push_back(m);
}

void draw_d3d12_fast(
    uint32_t prog_id,
    const D3D12RenderState& state,
    uint32_t gl_mode,
    uint32_t first_vertex,
    uint32_t count,
    bool indexed,
    uint32_t index_type,
    const D3D12FastEboRef& ebo,
    const uint8_t* uniform_data,
    uint32_t uniform_bytes,
    uint64_t uniform_version,
    const uint32_t bound_tex_ids[8],
    uint32_t active_attr_mask,
    const D3D12FastAttrRef attrs[16],
    const D3D12FastVaoLayout* vao_hint,
    uint32_t eff_uniform_bytes) {
    if (g_d3d.tmp_audit_enabled) ++g_d3d.tmp_draws;
    TmpScopedNsTimer draw_timer(g_d3d.tmp_audit_enabled, &g_d3d.tmp_draw_ns);
    if (!g_d3d.initialized || count == 0) return;
    const D3D12ProgramEntry* prog_ptr = find_program_fast(prog_id);
    if (!prog_ptr) return;
    const D3D12ProgramEntry& prog = *prog_ptr;

    const uint32_t num_attrs = static_cast<uint32_t>(prog.attribs.size());
    if (num_attrs == 0 || (indexed && index_type != 0x1403 && index_type != 0x1405)) {
        D3D12VertexAttrDraw legacy_attrs[16]{};
        for (uint32_t i = 0; i < 16; ++i) {
            legacy_attrs[i].size = static_cast<int32_t>(attrs[i].size);
            legacy_attrs[i].type = attrs[i].type;
            legacy_attrs[i].normalized = (attrs[i].normalized != 0);
            legacy_attrs[i].stride = static_cast<int32_t>(attrs[i].stride);
            for (int c = 0; c < 4; ++c) legacy_attrs[i].default_val[c] = attrs[i].default_val[c];
            if (attrs[i].enabled && attrs[i].vbo_data && attrs[i].pointer_offset < attrs[i].vbo_size) {
                legacy_attrs[i].base_ptr = attrs[i].vbo_data + attrs[i].pointer_offset;
                legacy_attrs[i].available_bytes = attrs[i].vbo_size - static_cast<size_t>(attrs[i].pointer_offset);
            }
        }
        const void* ebo_ptr = (indexed && ebo.ebo_data && ebo.index_byte_offset < ebo.ebo_size)
            ? (ebo.ebo_data + ebo.index_byte_offset) : nullptr;
        const size_t ebo_avail = ebo_ptr ? (ebo.ebo_size - static_cast<size_t>(ebo.index_byte_offset)) : 0;
        draw_d3d12(prog_id, state, gl_mode, first_vertex, count, indexed, index_type,
                   ebo_ptr, ebo_avail, uniform_data, uniform_bytes, bound_tex_ids,
                   active_attr_mask, legacy_attrs);
        return;
    }

    if (!g_d3d.frame_recording) begin_d3d12_frame();
    if (!g_d3d.frame_recording) return;
    flush_pending_texture_uploads();
    if (!check_fbo_depth_ready()) return;

    const ResolvedTopo topo = resolve_topology(gl_mode);
    const size_t idx_bytes = (index_type == 0x1405) ? 4 : 2;
    uint32_t draw_count = count;
    if (indexed) {
        if (!ebo.ebo_data || ebo.index_byte_offset >= ebo.ebo_size ||
            (ebo.index_byte_offset % idx_bytes) != 0) {
            return;
        }
        const size_t avail_bytes = ebo.ebo_size - static_cast<size_t>(ebo.index_byte_offset);
        const uint32_t avail_idx = static_cast<uint32_t>(avail_bytes / idx_bytes);
        draw_count = std::min<uint32_t>(draw_count, avail_idx);
        if (draw_count == 0) return;
    }

    // 1. Determine whether all shader attributes can bind directly via native DXGI input slots
    bool can_native = false;
    uint8_t native_mask = 0;
    std::array<uint8_t, 8> native_fmts{};
    std::array<uint32_t, 8> attr_eff_strides{};
    std::array<uint32_t, 8> attr_nat_strides{};

    D3D12State::FastVaoEntry* vao_slot_ptr = nullptr;
    bool vao_hit = false;
    if (vao_hint && vao_hint->vao_gen != 0) {
        const size_t vslot = ((uint64_t(prog_id) * 0x9E3779B97F4A7C15ULL) ^
                              (uint64_t(vao_hint->vao_id) * 0xBF58476D1CE4E5B9ULL) ^
                              vao_hint->vao_gen) & (D3D12State::kFastVaoCacheSize - 1);
        vao_slot_ptr = &g_d3d.fast_vao_cache[vslot];
        if (vao_slot_ptr->valid &&
            vao_slot_ptr->prog_id == prog_id &&
            vao_slot_ptr->vao_id == vao_hint->vao_id &&
            vao_slot_ptr->vao_gen == vao_hint->vao_gen &&
            vao_slot_ptr->default_attr_seq == vao_hint->default_attr_seq) {
            vao_hit = true;
            can_native = vao_slot_ptr->can_native;
            native_mask = vao_slot_ptr->native_mask;
            native_fmts = vao_slot_ptr->native_fmts;
            attr_eff_strides = vao_slot_ptr->attr_eff_strides;
            attr_nat_strides = vao_slot_ptr->attr_nat_strides;
        }
    }

    if (!vao_hit) {
        can_native = (num_attrs <= 8);
        for (uint32_t a = 0; a < num_attrs && can_native; ++a) {
            const int32_t loc = prog.attribs[a].location;
            if (loc < 0 || loc >= 16 || (active_attr_mask & (1u << loc)) == 0) {
                can_native = false;
                break;
            }
            const D3D12FastAttrRef& fa = attrs[loc];
            if (fa.vbo_id == 0 || !fa.vbo_data || fa.pointer_offset >= fa.vbo_size) {
                can_native = false;
                break;
            }
            const DXGI_FORMAT fmt = map_gl_attrib_to_dxgi(fa.size, fa.type, fa.normalized);
            if (fmt == DXGI_FORMAT_UNKNOWN) {
                can_native = false;
                break;
            }
            if (fa.size < 4) {
                const bool def_ok = (fa.default_val[3] == 1.0f) &&
                                    (fa.size >= 3 || fa.default_val[2] == 0.0f) &&
                                    (fa.size >= 2 || fa.default_val[1] == 0.0f);
                if (!def_ok) {
                    can_native = false;
                    break;
                }
            }
            const uint32_t nat_stride = gl_attrib_natural_stride(fa.size, fa.type);
            const uint32_t eff_stride = (fa.stride > 0) ? fa.stride : nat_stride;
            uint32_t req_align = 1u;
            if (fa.type == 0x1406) req_align = 4u;
            else if (fa.type == 0x1402 || fa.type == 0x1403 || fa.type == 0x140B || fa.type == 0x8D61) req_align = 2u;
            if (eff_stride == 0 || eff_stride > 2048u ||
                (eff_stride % req_align) != 0 || (fa.pointer_offset % req_align) != 0) {
                can_native = false;
                break;
            }
            native_mask |= static_cast<uint8_t>(1u << a);
            native_fmts[a] = static_cast<uint8_t>(fmt);
            attr_eff_strides[a] = eff_stride;
            attr_nat_strides[a] = nat_stride;
        }
        if (vao_slot_ptr) {
            vao_slot_ptr->prog_id = prog_id;
            vao_slot_ptr->vao_id = vao_hint->vao_id;
            vao_slot_ptr->vao_gen = vao_hint->vao_gen;
            vao_slot_ptr->default_attr_seq = vao_hint->default_attr_seq;
            vao_slot_ptr->can_native = can_native;
            vao_slot_ptr->native_mask = native_mask;
            vao_slot_ptr->native_fmts = native_fmts;
            vao_slot_ptr->attr_eff_strides = attr_eff_strides;
            vao_slot_ptr->attr_nat_strides = attr_nat_strides;
            vao_slot_ptr->valid = true;
        }
    }

    if (can_native && !indexed) {
        for (uint32_t a = 0; a < num_attrs; ++a) {
            const int32_t loc = prog.attribs[a].location;
            const D3D12FastAttrRef& fa = attrs[loc];
            const size_t avail_v = fa.vbo_size - static_cast<size_t>(fa.pointer_offset);
            const size_t need_v = static_cast<size_t>(first_vertex + draw_count - 1) * attr_eff_strides[a] + attr_nat_strides[a];
            if (need_v > avail_v) {
                can_native = false;
                break;
            }
        }
    }

    const uint8_t target = (g_d3d.bound_fbo != 0) ? uint8_t{1} : static_cast<uint8_t>(target_samples() * 2u);
    const uint8_t eff_mask = can_native ? native_mask : 0u;
    ID3D12PipelineState* pso = nullptr;
    PSOKey pso_key{};
    bool used_fast_state_pso = false;
    D3D12State::FastStatePsoEntry* sp_slot = nullptr;

    if (vao_hint && vao_hint->state_seq != 0) {
        uint64_t sh = (uint64_t(prog_id) * 0x9E3779B97F4A7C15ULL) ^
                      (vao_hint->state_seq * 0xBF58476D1CE4E5B9ULL) ^
                      (uint64_t(target) << 8) ^
                      (uint64_t(topo.type) << 4) ^
                      uint64_t(eff_mask);
        if (can_native) {
            uint64_t fmts_u64 = 0;
            std::memcpy(&fmts_u64, native_fmts.data(), 8);
            sh ^= fmts_u64 * 0x94D049BB133111EBULL;
        }
        sp_slot = &g_d3d.fast_state_pso_cache[sh & (D3D12State::kFastStatePsoCacheSize - 1)];
        if (sp_slot->valid &&
            sp_slot->prog_id == prog_id &&
            sp_slot->state_seq == vao_hint->state_seq &&
            sp_slot->target == target &&
            sp_slot->topo_type == static_cast<uint8_t>(topo.type) &&
            sp_slot->attr_native_mask == eff_mask &&
            (!can_native || sp_slot->attr_dxgi_formats == native_fmts)) {
            pso = sp_slot->pso;
            used_fast_state_pso = true;
        }
    }

    if (!pso) {
        pso_key = build_pso_key(prog_id, state, topo.type);
        if (can_native) {
            pso_key.attr_native_mask = native_mask;
            pso_key.attr_dxgi_formats = native_fmts;
        }
        pso = (g_d3d.last_pso_key_valid && pso_key == g_d3d.last_pso_key && g_d3d.cached_pso)
            ? g_d3d.cached_pso
            : get_or_create_pso(pso_key, prog);
        if (!pso) return;
        if (sp_slot && vao_hint && vao_hint->state_seq != 0) {
            sp_slot->prog_id = prog_id;
            sp_slot->state_seq = vao_hint->state_seq;
            sp_slot->target = target;
            sp_slot->topo_type = static_cast<uint8_t>(topo.type);
            sp_slot->attr_native_mask = eff_mask;
            if (can_native) sp_slot->attr_dxgi_formats = native_fmts;
            else sp_slot->attr_dxgi_formats.fill(0);
            sp_slot->pso = pso;
            sp_slot->valid = true;
        }
    }

    // 2. If non-native, compute/lookup [min_v..max_v] bounds (cached for static EBOs)
    uint32_t vert_start = first_vertex;
    uint32_t vert_count = draw_count;
    if (!can_native && indexed) {
        const uint8_t* raw = ebo.ebo_data + ebo.index_byte_offset;
        uint32_t min_v = UINT32_MAX;
        uint32_t max_v = 0;
        bool bounds_found = false;
        D3D12State::EboBoundsKey bkey{};
        const bool cache_bounds = (ebo.ebo_mutations <= 4 && ebo.ebo_version != 0);
        if (cache_bounds) {
            bkey = {ebo.ebo_id, ebo.ebo_version, ebo.index_byte_offset, draw_count, index_type};
            if (auto bit = g_d3d.ebo_bounds_cache.find(bkey); bit != g_d3d.ebo_bounds_cache.end()) {
                min_v = static_cast<uint32_t>(bit->second >> 32);
                max_v = static_cast<uint32_t>(bit->second & 0xFFFFFFFFu);
                bounds_found = true;
            }
        }
        if (!bounds_found) {
            if (index_type == 0x1405) {
                const auto* src32 = reinterpret_cast<const uint32_t*>(raw);
                for (uint32_t i = 0; i < draw_count; ++i) {
                    const uint32_t idx = src32[i];
                    if (idx < min_v) min_v = idx;
                    if (idx > max_v) max_v = idx;
                }
            } else {
                const auto* src16 = reinterpret_cast<const uint16_t*>(raw);
                for (uint32_t i = 0; i < draw_count; ++i) {
                    const uint32_t idx = src16[i];
                    if (idx < min_v) min_v = idx;
                    if (idx > max_v) max_v = idx;
                }
            }
            if (min_v == UINT32_MAX) min_v = 0;
            if (cache_bounds) {
                g_d3d.ebo_bounds_cache.emplace(bkey, (uint64_t(min_v) << 32) | max_v);
            }
        }
        if (min_v > static_cast<uint32_t>(INT32_MAX)) return;
        vert_start = min_v;
        vert_count = (max_v >= min_v) ? (max_v - min_v + 1) : 1;
    }

    // 3. Stage VB(s), EBO, CB, and SRV table cleanly (retrying once if a ring split occurs)
    D3D12_VERTEX_BUFFER_VIEW vbvs[8]{};
    D3D12_GPU_VIRTUAL_ADDRESS ebo_gpu_va = 0;
    D3D12_GPU_VIRTUAL_ADDRESS cb_addr = 0;
    uint32_t srv_slot = 0;
    uint32_t sampler_table = 0;

    const uint32_t copy_bytes = (eff_uniform_bytes > 0u && eff_uniform_bytes < uniform_bytes)
        ? eff_uniform_bytes : uniform_bytes;
    const uint32_t cb_aligned = (std::max(16u, copy_bytes) + 255u) & ~255u;
    const uint32_t conv_stride_bytes = std::max(16u, num_attrs * 16u);

    for (int attempt = 0; attempt < 2; ++attempt) {
        const uint64_t seq0 = g_d3d.frame_seq;

        if (can_native) {
            bool ok = true;
            uint32_t last_vbo_id = 0;
            D3D12_GPU_VIRTUAL_ADDRESS last_vbo_va = 0;
            for (uint32_t a = 0; a < num_attrs; ++a) {
                const int32_t loc = prog.attribs[a].location;
                const D3D12FastAttrRef& fa = attrs[loc];
                D3D12_GPU_VIRTUAL_ADDRESS vbo_va = last_vbo_va;
                if (fa.vbo_id != last_vbo_id) {
                    uint32_t chunk_idx = UINT32_MAX;
                    if (!ensure_raw_gpu_buffer(fa.vbo_id, fa.vbo_version, fa.vbo_mutations,
                                               fa.vbo_data, fa.vbo_size, vbo_va, chunk_idx)) {
                        ok = false;
                        break;
                    }
                    last_vbo_id = fa.vbo_id;
                    last_vbo_va = vbo_va;
                }
                vbvs[a].BufferLocation = vbo_va + fa.pointer_offset;
                vbvs[a].SizeInBytes = static_cast<UINT>(fa.vbo_size - static_cast<size_t>(fa.pointer_offset));
                vbvs[a].StrideInBytes = attr_eff_strides[a];
            }
            if (!ok) return;
        } else {
            bool all_vbos_static = (!indexed || ebo.ebo_mutations <= 4);
            D3D12State::ConvertedVbKey ck{};
            uint64_t sig = 14695981039346656037ULL;
            mix_fnv64(sig, prog_id);
            mix_fnv64(sig, vert_start);
            bool have_primary = false;
            for (uint32_t a = 0; a < num_attrs; ++a) {
                const int32_t loc = prog.attribs[a].location;
                mix_fnv64(sig, static_cast<uint64_t>(loc + 1));
                if (loc >= 0 && loc < 16 && (active_attr_mask & (1u << loc))) {
                    const D3D12FastAttrRef& fa = attrs[loc];
                    if (fa.vbo_id == 0 || fa.vbo_mutations > 4) all_vbos_static = false;
                    if (!have_primary && fa.vbo_id != 0) {
                        ck.primary_vbo = fa.vbo_id;
                        ck.primary_ver = fa.vbo_version;
                        ck.primary_ptr = fa.pointer_offset;
                        have_primary = true;
                    }
                    mix_fnv64(sig, fa.vbo_id);
                    mix_fnv64(sig, fa.vbo_version);
                    mix_fnv64(sig, fa.pointer_offset);
                    mix_fnv64(sig, (uint64_t(fa.size) << 32) | fa.type);
                    mix_fnv64(sig, (uint64_t(fa.stride) << 8) | fa.normalized);
                } else if (loc >= 0 && loc < 16) {
                    const D3D12FastAttrRef& fa = attrs[loc];
                    uint64_t d01 = 0, d23 = 0;
                    std::memcpy(&d01, &fa.default_val[0], 8);
                    std::memcpy(&d23, &fa.default_val[2], 8);
                    mix_fnv64(sig, d01);
                    mix_fnv64(sig, d23);
                }
            }
            if (!have_primary) all_vbos_static = false;
            ck.vert_count = vert_count;
            ck.active_mask = active_attr_mask;
            ck.layout_sig = sig;

            bool got_conv = false;
            if (all_vbos_static) {
                if (auto cit = g_d3d.converted_vb_cache.find(ck); cit != g_d3d.converted_vb_cache.end()) {
                    vbvs[0].BufferLocation = cit->second.gpu_va;
                    vbvs[0].SizeInBytes = vert_count * cit->second.stride_bytes;
                    vbvs[0].StrideInBytes = cit->second.stride_bytes;
                    got_conv = true;
                }
            }
            if (!got_conv) {
                const size_t vb_bytes = static_cast<size_t>(vert_count) * conv_stride_bytes;
                const size_t total_floats = static_cast<size_t>(vert_count) * num_attrs * 4;
                g_d3d.scratch_verts.resize(total_floats);
                float* scratch_base = g_d3d.scratch_verts.data();
                const size_t v_stride_floats = static_cast<size_t>(num_attrs) * 4;
                static constexpr float kFallbackDef[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                for (uint32_t a = 0; a < num_attrs; ++a) {
                    const int32_t loc = prog.attribs[a].location;
                    float* col_dst = scratch_base + static_cast<size_t>(a) * 4;
                    if (loc >= 0 && loc < 16 && (active_attr_mask & (1u << loc))) {
                        const D3D12FastAttrRef& fa = attrs[loc];
                        D3D12VertexAttrDraw da{};
                        da.size = static_cast<int32_t>(fa.size);
                        da.type = fa.type;
                        da.normalized = (fa.normalized != 0);
                        da.stride = static_cast<int32_t>(fa.stride);
                        for (int c = 0; c < 4; ++c) da.default_val[c] = fa.default_val[c];
                        if (fa.vbo_data && fa.pointer_offset < fa.vbo_size) {
                            da.base_ptr = fa.vbo_data + fa.pointer_offset;
                            da.available_bytes = fa.vbo_size - static_cast<size_t>(fa.pointer_offset);
                        }
                        unpack_attrib_column(da, vert_start, vert_count, col_dst, v_stride_floats);
                    } else if (loc >= 0 && loc < 16) {
                        fill_attrib_const(col_dst, vert_count, v_stride_floats, attrs[loc].default_val);
                    } else {
                        fill_attrib_const(col_dst, vert_count, v_stride_floats, kFallbackDef);
                    }
                }
                uint32_t chunk_idx = UINT32_MAX;
                D3D12_GPU_VIRTUAL_ADDRESS conv_va = 0;
                if (all_vbos_static && upload_to_static_vram_pool(scratch_base, vb_bytes, 16, chunk_idx, conv_va)) {
                    g_d3d.converted_vb_cache.emplace(ck, D3D12State::ConvertedVbEntry{chunk_idx, conv_va, conv_stride_bytes, vert_count});
                } else {
                    UploadAllocation vb_alloc{};
                    if (!alloc_frame_upload(vb_bytes, 16, vb_alloc)) return;
                    std::memcpy(vb_alloc.cpu_ptr, scratch_base, vb_bytes);
                    conv_va = vb_alloc.gpu_addr;
                }
                vbvs[0].BufferLocation = conv_va;
                vbvs[0].SizeInBytes = static_cast<UINT>(vb_bytes);
                vbvs[0].StrideInBytes = conv_stride_bytes;
            }
        }

        if (indexed) {
            uint32_t ebo_chunk = UINT32_MAX;
            if (!ensure_raw_gpu_buffer(ebo.ebo_id, ebo.ebo_version, ebo.ebo_mutations,
                                       ebo.ebo_data, ebo.ebo_size, ebo_gpu_va, ebo_chunk)) {
                return;
            }
        }

        if (g_d3d.cached_cb_prog_id == prog_id &&
            g_d3d.cached_cb_ver == uniform_version &&
            g_d3d.cached_cb_size >= cb_aligned &&
            g_d3d.cached_cb_addr != 0) {
            cb_addr = g_d3d.cached_cb_addr;
        } else {
            UploadAllocation cb_alloc{};
            if (!alloc_frame_upload(cb_aligned, 256, cb_alloc)) return;
            if (uniform_data && copy_bytes > 0) {
                std::memcpy(cb_alloc.cpu_ptr, uniform_data, copy_bytes);
            } else {
                std::memset(cb_alloc.cpu_ptr, 0, cb_aligned);
            }
            cb_addr = cb_alloc.gpu_addr;
            g_d3d.cached_cb_prog_id = prog_id;
            g_d3d.cached_cb_ver = uniform_version;
            g_d3d.cached_cb_size = cb_aligned;
            g_d3d.cached_cb_addr = cb_addr;
        }

        if (!resolve_srv_table(bound_tex_ids, srv_slot, sampler_table)) return;
        if (g_d3d.frame_seq == seq0) break;
    }

    // 4. Transition any dirty static VRAM chunks to GENERIC_READ, bind state, and draw
    if (g_d3d.static_chunk_copy_dest_mask != 0 || g_d3d.static_chunk_over64_dirty) {
        for (uint32_t ci = 0; ci < static_cast<uint32_t>(g_d3d.static_vram_chunks.size()); ++ci) {
            transition_static_chunk(g_d3d.static_vram_chunks[ci],
                                    D3D12_RESOURCE_STATE_GENERIC_READ);
        }
        g_d3d.static_chunk_copy_dest_mask = 0;
        g_d3d.static_chunk_over64_dirty = false;
    }

    bind_draw_pipeline_state(pso, state, topo.d3d, cb_addr, srv_slot, sampler_table);
    if (used_fast_state_pso) {
        g_d3d.last_pso_key_valid = false;
    } else {
        g_d3d.last_pso_key = pso_key;
        g_d3d.last_pso_key_valid = true;
    }

    const UINT vb_cnt = can_native ? num_attrs : 1u;
    bool vb_same = (g_d3d.cached_vb_count == vb_cnt);
    if (vb_same) {
        for (UINT vi = 0; vi < vb_cnt; ++vi) {
            if (g_d3d.cached_vbvs[vi].BufferLocation != vbvs[vi].BufferLocation ||
                g_d3d.cached_vbvs[vi].SizeInBytes    != vbvs[vi].SizeInBytes ||
                g_d3d.cached_vbvs[vi].StrideInBytes  != vbvs[vi].StrideInBytes) {
                vb_same = false;
                break;
            }
        }
    }
    if (!vb_same) {
        g_d3d.command_list->IASetVertexBuffers(0, vb_cnt, vbvs);
        g_d3d.cached_vb_count = vb_cnt;
        for (UINT vi = 0; vi < vb_cnt && vi < 8u; ++vi) {
            g_d3d.cached_vbvs[vi] = vbvs[vi];
        }
    }

    if (g_d3d.scene.upscaler && g_d3d.bound_fbo == 0 && state.depth_test && state.depth_write) {
        observe_scene_draw(prog, uniform_data, uniform_bytes, topo, can_native, native_fmts, vbvs, indexed ? &ebo : nullptr, ebo_gpu_va,
                           index_type, attrs, first_vertex, draw_count, vert_start);
    }

    if (indexed) {
        const DXGI_FORMAT ib_fmt = (index_type == 0x1405) ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
        const UINT ib_size = static_cast<UINT>(ebo.ebo_size);
        if (g_d3d.cached_ib_va != ebo_gpu_va ||
            g_d3d.cached_ib_size != ib_size ||
            g_d3d.cached_ib_fmt != ib_fmt) {
            D3D12_INDEX_BUFFER_VIEW ibv{ebo_gpu_va, ib_size, ib_fmt};
            g_d3d.command_list->IASetIndexBuffer(&ibv);
            g_d3d.cached_ib_va = ebo_gpu_va;
            g_d3d.cached_ib_size = ib_size;
            g_d3d.cached_ib_fmt = ib_fmt;
        }
        const UINT start_idx = static_cast<UINT>(ebo.index_byte_offset / idx_bytes);
        const INT base_vtx = can_native ? 0 : -static_cast<INT>(vert_start);
        g_d3d.command_list->DrawIndexedInstanced(draw_count, 1, start_idx, base_vtx, 0);
    } else {
        g_d3d.command_list->DrawInstanced(draw_count, 1, can_native ? first_vertex : 0, 0);
    }
}

void notify_d3d12_buffer_deleted(uint32_t buf_id) {
    if (!g_d3d.initialized || buf_id == 0) return;
    const auto bd_t0 = g_d3d.tmp_audit_enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (buf_id < g_d3d.raw_gpu_bufs.size()) {
        const auto& e = g_d3d.raw_gpu_bufs[buf_id];
        retire_static_range(e.chunk_idx, e.static_gpu_va, e.static_size);
        g_d3d.raw_gpu_bufs[buf_id] = D3D12State::RawGpuBufEntry{};
    }
    std::erase_if(g_d3d.ebo_bounds_cache, [buf_id](const auto& kv) {
        return kv.first.ebo_id == buf_id;
    });
    std::erase_if(g_d3d.converted_vb_cache, [buf_id](const auto& kv) {
        if (kv.first.primary_vbo != buf_id) return false;
        const auto& e = kv.second;
        retire_static_range(e.chunk_idx, e.gpu_va, static_cast<size_t>(e.vert_count) * e.stride_bytes);
        return true;
    });
    if (g_d3d.tmp_audit_enabled) {
        ++g_d3d.tmp_buf_del_cnt;
        g_d3d.tmp_buf_del_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - bd_t0).count());
    }
}

void end_d3d12_frame_and_present(uint32_t sync_interval) {
    if (!g_d3d.initialized) return;
    if (!g_d3d.frame_recording) begin_d3d12_frame();
    if (!g_d3d.frame_recording) return;

    if (g_d3d.bound_fbo != 0) {
        bind_d3d12_framebuffer(0, 0, 0, g_d3d.width, g_d3d.height);
    }
    resolve_d3d12_scene(); // when the frame had no HUD to end the scene before

    flush_pending_texture_uploads();

    if (g_d3d.video_overlay_active && g_d3d.video_width > 0 && g_d3d.video_height > 0) {
        auto ensure_video_pso = [&]() -> bool {
            if (g_d3d.video_pso) return true;
            static constexpr const char* kVideoVS = R"(
                cbuffer VideoCB : register(b0) { float4 scale_xy; };
                struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
                VSOut main(uint id : SV_VertexID) {
                    float2 pos[4] = { float2(-1, -1), float2(-1, 1), float2(1, -1), float2(1, 1) };
                    float2 uv[4]  = { float2(0, 1),   float2(0, 0),  float2(1, 1),  float2(1, 0) };
                    VSOut o;
                    o.pos = float4(pos[id] * scale_xy.xy, 0.0f, 1.0f);
                    o.uv  = uv[id];
                    return o;
                }
            )";
            static constexpr const char* kVideoPS = R"(
                Texture2D video_tex : register(t0);
                SamplerState video_samp : register(s0);
                struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
                float4 main(VSOut i) : SV_TARGET {
                    return video_tex.Sample(video_samp, i.uv);
                }
            )";
            ComPtr<ID3DBlob> vs_blob, ps_blob, err_blob;
            if (FAILED(D3DCompile(kVideoVS, std::strlen(kVideoVS), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vs_blob, &err_blob))) {
                return false;
            }
            if (FAILED(D3DCompile(kVideoPS, std::strlen(kVideoPS), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps_blob, &err_blob))) {
                return false;
            }
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = g_d3d.root_signature.Get();
            desc.VS = {vs_blob->GetBufferPointer(), vs_blob->GetBufferSize()};
            desc.PS = {ps_blob->GetBufferPointer(), ps_blob->GetBufferSize()};
            desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            desc.SampleMask = UINT_MAX;
            desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            desc.RasterizerState.DepthClipEnable = FALSE;
            desc.DepthStencilState.DepthEnable = FALSE;
            desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            desc.NumRenderTargets = 1;
            desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
            desc.SampleDesc.Count = 1;
            return SUCCEEDED(g_d3d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&g_d3d.video_pso)));
        };

        auto vtit = g_d3d.textures.find(D3D12State::kVideoOverlayTexId);
        if (vtit != g_d3d.textures.end() && vtit->second.resource && vtit->second.in_srv_state && ensure_video_pso()) {
            if (g_d3d.upload_cursors[g_d3d.frame_index] + 256 > kUploadBytesPerFrame ||
                g_d3d.srv_cursors[g_d3d.frame_index] + kMaxSamplers > kSrvPerFrame) {
                split_command_list_and_wait();
            }

            UploadAllocation cb_alloc;
            if (alloc_upload_slice(256, 256, cb_alloc)) {
                float win_aspect = static_cast<float>(g_d3d.width) / static_cast<float>(std::max(1u, g_d3d.height));
                float vid_aspect = static_cast<float>(g_d3d.video_width) / static_cast<float>(std::max(1u, g_d3d.video_height));
                float sx = (vid_aspect < win_aspect) ? (vid_aspect / win_aspect) : 1.0f;
                float sy = (vid_aspect > win_aspect) ? (win_aspect / vid_aspect) : 1.0f;
                float cb_vals[4] = {sx, sy, 0.0f, 0.0f};
                std::memcpy(cb_alloc.cpu_ptr, cb_vals, sizeof(cb_vals));

                uint32_t& srv_cursor = g_d3d.srv_cursors[g_d3d.frame_index];
                uint32_t dst_slot = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + srv_cursor;
                srv_cursor += kMaxSamplers;

                std::array<D3D12_CPU_DESCRIPTOR_HANDLE, kMaxSamplers> src_handles;
                std::array<UINT, kMaxSamplers> src_sizes;
                for (uint32_t i = 0; i < kMaxSamplers; i++) {
                    src_handles[i] = cpu_srv_handle(i == 0 ? vtit->second.cpu_slot : 0);
                    src_sizes[i] = 1;
                }
                D3D12_CPU_DESCRIPTOR_HANDLE dst_start = gpu_srv_cpu_handle(dst_slot);
                UINT dst_size = kMaxSamplers;
                g_d3d.device->CopyDescriptors(
                    1, &dst_start, &dst_size,
                    kMaxSamplers, src_handles.data(), src_sizes.data(),
                    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

                constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                g_d3d.command_list->ClearRenderTargetView(current_rtv(), kBlack, 0, nullptr);
                g_d3d.cleared_this_frame = true;

                D3D12_VIEWPORT full_vp{0.0f, 0.0f, static_cast<float>(g_d3d.width), static_cast<float>(g_d3d.height), 0.0f, 1.0f};
                D3D12_RECT full_sc{0, 0, static_cast<LONG>(g_d3d.width), static_cast<LONG>(g_d3d.height)};
                g_d3d.command_list->RSSetViewports(1, &full_vp);
                g_d3d.command_list->RSSetScissorRects(1, &full_sc);
                g_d3d.command_list->SetPipelineState(g_d3d.video_pso.Get());
                g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                g_d3d.command_list->IASetVertexBuffers(0, 0, nullptr);
                g_d3d.cached_vb_count = 0;
                g_d3d.command_list->SetGraphicsRootConstantBufferView(0, cb_alloc.gpu_addr);
                g_d3d.command_list->SetGraphicsRootDescriptorTable(1, gpu_srv_gpu_handle(dst_slot));

                // Clamp/Clamp sampler table (index 1)
                D3D12_GPU_DESCRIPTOR_HANDLE samp_gpu = g_d3d.sampler_heap->GetGPUDescriptorHandleForHeapStart();
                samp_gpu.ptr += static_cast<SIZE_T>(1) * 8 * g_d3d.sampler_descriptor_size;
                g_d3d.command_list->SetGraphicsRootDescriptorTable(2, samp_gpu);
                g_d3d.command_list->DrawInstanced(4, 1, 0, 0);
            }
        }
    }

    if (!g_d3d.cleared_this_frame) {
        constexpr float kDefaultBg[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        g_d3d.command_list->ClearRenderTargetView(current_rtv(), kDefaultBg, 0, nullptr);
    }

    paint_content_bars();

    // Fallback rain droplet draw when PS2 post-process is disabled for this frame.
    if (!g_d3d.loading_bar_active && !g_d3d.rain_droplets_drawn_this_frame) {
        draw_d3d12_rain_droplets_internal(/*copy_backbuffer=*/true);
    }

    apply_exposure();

    // The pause menu's hub blurs the game behind it (apply_menu_blur), then the menus are drawn over.
    paint_content_bars(); // the rain falls on the whole window
    if (!g_d3d.loading_bar_active && g_d3d.pre_overlay_hook) g_d3d.pre_overlay_hook();
    if (!g_d3d.loading_bar_active) apply_menu_blur(lcs::ui_overlay::menu_backdrop_blur());

    // The game presents its own frames while it loads: the bar goes over them.
    if (g_d3d.loading_bar_active && !g_d3d.video_overlay_active && g_d3d.width >= 64 && g_d3d.height >= 64) {
        for (const gfx::LoadingBarRect& r : gfx::loading_bar_rects(g_d3d.width, g_d3d.height, g_d3d.loading_bar_progress)) {
            const D3D12_RECT rect{r.x, r.y, r.x + r.w, r.y + r.h};
            if (r.w > 0) g_d3d.command_list->ClearRenderTargetView(current_rtv(), r.color, 1, &rect);
        }
    }

    // Render Dear ImGui in-game menus (F2 Settings, F5 Trainer, Notices, FPS Counter) only when active
    if (!g_d3d.loading_bar_active && lcs::ui_overlay::has_visible_overlay()) {
        const D3D12_VIEWPORT ui_vp{0.0f, 0.0f, static_cast<float>(g_d3d.width), static_cast<float>(g_d3d.height), 0.0f, 1.0f};
        const D3D12_RECT ui_sc{0, 0, static_cast<LONG>(g_d3d.width), static_cast<LONG>(g_d3d.height)};
        g_d3d.command_list->RSSetViewports(1, &ui_vp);
        g_d3d.command_list->RSSetScissorRects(1, &ui_sc);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = current_rtv();
        g_d3d.command_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        lcs::ui_overlay::render_d3d12(g_d3d.command_list.Get());
    }

    std::string pending_shot;
    ComPtr<ID3D12Resource> shot_rb;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT shot_fp{};
    UINT64 shot_total_bytes = 0;
    uint32_t shot_w = 0;
    uint32_t shot_h = 0;
    bool transitioned_to_present = false;

    static const bool s_diag_load_gray = [] {
        const char* e = std::getenv("LCS_DIAG_LOAD_GRAY");
        return e && e[0] == '1';
    }();
    const uint32_t pres_seq = ++g_d3d.diag_present_seq;
    const bool gray_inspect_this = s_diag_load_gray && pres_seq <= 160;
    const bool had_explicit_shot = !g_d3d.screenshot_path.empty();
    if ((had_explicit_shot || gray_inspect_this) && g_d3d.render_targets[g_d3d.frame_index]) {
        if (had_explicit_shot) {
            std::swap(pending_shot, g_d3d.screenshot_path);
        }
        const D3D12_RESOURCE_DESC rt_desc = g_d3d.render_targets[g_d3d.frame_index]->GetDesc();
        UINT num_rows = 0;
        UINT64 row_bytes = 0;
        g_d3d.device->GetCopyableFootprints(&rt_desc, 0, 1, 0, &shot_fp, &num_rows, &row_bytes, &shot_total_bytes);

        D3D12_HEAP_PROPERTIES rb_heap{};
        rb_heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rb_desc{};
        rb_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rb_desc.Width = shot_total_bytes;
        rb_desc.Height = 1;
        rb_desc.DepthOrArraySize = 1;
        rb_desc.MipLevels = 1;
        rb_desc.SampleDesc.Count = 1;
        rb_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (SUCCEEDED(g_d3d.device->CreateCommittedResource(
                &rb_heap, D3D12_HEAP_FLAG_NONE, &rb_desc,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&shot_rb)))) {
            shot_w = static_cast<uint32_t>(rt_desc.Width);
            shot_h = rt_desc.Height;

            D3D12_RESOURCE_BARRIER b_copy{};
            b_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b_copy.Transition.pResource = g_d3d.render_targets[g_d3d.frame_index].Get();
            b_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            b_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            b_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            g_d3d.command_list->ResourceBarrier(1, &b_copy);

            D3D12_TEXTURE_COPY_LOCATION src_loc{};
            src_loc.pResource = g_d3d.render_targets[g_d3d.frame_index].Get();
            src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src_loc.SubresourceIndex = 0;
            D3D12_TEXTURE_COPY_LOCATION dst_loc{};
            dst_loc.pResource = shot_rb.Get();
            dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst_loc.PlacedFootprint = shot_fp;
            g_d3d.command_list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

            D3D12_RESOURCE_BARRIER b_pres{};
            b_pres.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b_pres.Transition.pResource = g_d3d.render_targets[g_d3d.frame_index].Get();
            b_pres.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            b_pres.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            b_pres.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            g_d3d.command_list->ResourceBarrier(1, &b_pres);
            transitioned_to_present = true;
        }
    }

    if (!transitioned_to_present) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = g_d3d.render_targets[g_d3d.frame_index].Get();
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_d3d.command_list->ResourceBarrier(1, &barrier);
    }

    const auto ex_t0 = g_d3d.tmp_audit_enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    HRESULT hr = g_d3d.command_list->Close();
    g_d3d.frame_recording = false;

    if (SUCCEEDED(hr)) {
        ID3D12CommandList* lists[] = {g_d3d.command_list.Get()};
        g_d3d.command_queue->ExecuteCommandLists(1, lists);
    }
    if (g_d3d.tmp_audit_enabled) {
        g_d3d.tmp_exec_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - ex_t0).count());
    }

    UINT present_flags = (sync_interval == 0 && g_d3d.tearing_supported) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    const auto p_t0 = g_d3d.tmp_audit_enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    check_device("IDXGISwapChain::Present", g_d3d.swap_chain->Present(sync_interval, present_flags));
    if (g_d3d.tmp_audit_enabled) {
        const auto p_t1 = std::chrono::steady_clock::now();
        g_d3d.tmp_pres_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(p_t1 - p_t0).count());
        const double wall_ms = (g_d3d.tmp_frame_start_ns > 0)
            ? (static_cast<double>(p_t1.time_since_epoch().count() - g_d3d.tmp_frame_start_ns) / 1e6) : 0.0;
        const double wait_ms = static_cast<double>(g_d3d.tmp_wait_ns) / 1e6;
        const double pres_ms = static_cast<double>(g_d3d.tmp_pres_ns) / 1e6;
        const double pso_ms  = static_cast<double>(g_d3d.tmp_pso_ns) / 1e6;
        const double tex_ms  = static_cast<double>(g_d3d.tmp_tex_ns) / 1e6;
        const double bdel_ms = static_cast<double>(g_d3d.tmp_buf_del_ns) / 1e6;
        const double draw_ms = static_cast<double>(g_d3d.tmp_draw_ns) / 1e6;
        const double ps2_ms  = static_cast<double>(g_d3d.tmp_ps2_ns) / 1e6;
        const double exec_ms = static_cast<double>(g_d3d.tmp_exec_ns) / 1e6;
        const double guest_ms = wall_ms - wait_ms - pres_ms - draw_ms - ps2_ms - exec_ms;
        if (g_d3d.tmp_draws > 500) {
            ++g_d3d.tmp_sum_frames;
            g_d3d.tmp_sum_wall += wall_ms; g_d3d.tmp_sum_wait += wait_ms; g_d3d.tmp_sum_pres += pres_ms;
            g_d3d.tmp_sum_pso  += pso_ms;  g_d3d.tmp_sum_tex  += tex_ms;  g_d3d.tmp_sum_bdel += bdel_ms;
            if (wall_ms > 10.5 || g_d3d.tmp_pso_cnt > 0 || g_d3d.tmp_split_cnt > 0 || (g_d3d.tmp_sum_frames % 250 == 0)) {
                std::cout << "  [TMP_D3D] f=" << g_d3d.frame_seq << " draws=" << g_d3d.tmp_draws
                          << " wall=" << wall_ms << " guest=" << guest_ms << " draw=" << draw_ms
                          << " ps2=" << ps2_ms << " exec=" << exec_ms << " wait=" << wait_ms << " pres=" << pres_ms
                          << " pso=" << pso_ms << "(n=" << g_d3d.tmp_pso_cnt << ")"
                          << " vscomp=" << (static_cast<double>(g_d3d.tmp_vscomp_ns) / 1e6)
                          << " tex=" << tex_ms << "(n=" << g_d3d.tmp_tex_cnt << ")"
                          << " texwait=" << (static_cast<double>(g_d3d.tmp_texwait_ns) / 1e6)
                          << "(n=" << g_d3d.tmp_texwait_cnt << ")"
                          << " texrec=" << (static_cast<double>(g_d3d.tmp_texrec_ns) / 1e6)
                          << "(n=" << g_d3d.tmp_texrec_cnt << ")"
                          << " bufup=" << (static_cast<double>(g_d3d.tmp_buf_up_ns) / 1e6)
                          << "(" << (g_d3d.tmp_buf_up_bytes >> 20) << "MB)"
                          << " bdel=" << bdel_ms << "(n=" << g_d3d.tmp_buf_del_cnt << ")"
                          << " vramMB=" << (g_d3d.static_vram_total_bytes / (1024 * 1024))
                          << " vramUsedMB=" << (g_d3d.static_vram_used_bytes / (1024 * 1024))
                          << " vramFail=" << g_d3d.tmp_vram_fail
                          << " upMB=" << (g_d3d.upload_cursors[g_d3d.frame_index] / (1024 * 1024))
                          << " splits=" << g_d3d.tmp_split_cnt
                          << " avgWall=" << (g_d3d.tmp_sum_wall / g_d3d.tmp_sum_frames)
                          << "\n" << std::flush;
            }
        }
    }

    const uint64_t signal_val = g_d3d.next_fence_value++;
    g_d3d.command_queue->Signal(g_d3d.fence.Get(), signal_val);
    g_d3d.fence_values[g_d3d.frame_index] = signal_val;
    if (g_d3d.thumb_pending && g_d3d.thumb_fence == 0) g_d3d.thumb_fence = signal_val;
    g_d3d.frame_index = g_d3d.swap_chain->GetCurrentBackBufferIndex();

    if (shot_rb && (!pending_shot.empty() || gray_inspect_this)) {
        if (g_d3d.fence->GetCompletedValue() < signal_val && g_d3d.fence_event.handle) {
            g_d3d.fence->SetEventOnCompletion(signal_val, g_d3d.fence_event.handle);
            WaitForSingleObject(g_d3d.fence_event.handle, 2000);
        }
        void* mapped = nullptr;
        D3D12_RANGE rb_range{0, static_cast<SIZE_T>(shot_total_bytes)};
        if (SUCCEEDED(shot_rb->Map(0, &rb_range, &mapped)) && mapped) {
            const uint8_t* src_bytes = static_cast<const uint8_t*>(mapped) + shot_fp.Offset;
            const size_t pitch = shot_fp.Footprint.RowPitch;
            if (gray_inspect_this && shot_w >= 16 && shot_h >= 16) {
                double sum_r = 0, sum_g = 0, sum_b = 0, sum_l = 0, sum_l2 = 0;
                double min_l = 255.0, max_l = 0.0;
                int n = 0;
                for (int gy = 1; gy <= 15; ++gy) {
                    const uint32_t y = (shot_h * static_cast<uint32_t>(gy)) / 16u;
                    const uint8_t* row = src_bytes + static_cast<size_t>(y) * pitch;
                    for (int gx = 1; gx <= 15; ++gx) {
                        const uint32_t x = (shot_w * static_cast<uint32_t>(gx)) / 16u;
                        const double r = row[x * 4 + 0];
                        const double g = row[x * 4 + 1];
                        const double b = row[x * 4 + 2];
                        const double l = 0.299 * r + 0.587 * g + 0.114 * b;
                        sum_r += r; sum_g += g; sum_b += b; sum_l += l; sum_l2 += l * l;
                        if (l < min_l) min_l = l;
                        if (l > max_l) max_l = l;
                        ++n;
                    }
                }
                const double mr = sum_r / n, mg = sum_g / n, mb = sum_b / n, ml = sum_l / n;
                const double var = std::max(0.0, sum_l2 / n - ml * ml);
                const double std_l = std::sqrt(var);
                const double chroma = std::max({std::abs(mr - mg), std::abs(mg - mb), std::abs(mr - mb)});
                const bool is_gray = (ml >= 20.0 && ml <= 230.0 && chroma <= 18.0 && std_l <= 30.0);
                static uint32_t s_gray_frame_count = 0;
                if (is_gray) ++s_gray_frame_count;
                std::cout << "  [LoadGray] p=" << pres_seq
                          << " rgb=(" << static_cast<int>(mr) << "," << static_cast<int>(mg) << "," << static_cast<int>(mb) << ")"
                          << " luma=[" << static_cast<int>(min_l) << ".." << static_cast<int>(max_l) << "] std=" << static_cast<int>(std_l)
                          << " clear=(" << g_d3d.last_clear_color[0] << "," << g_d3d.last_clear_color[1] << "," << g_d3d.last_clear_color[2] << ")"
                          << " cleared=" << (g_d3d.cleared_this_frame ? 1 : 0)
                          << " lbar=" << (g_d3d.loading_bar_active ? 1 : 0)
                          << " vid=" << (g_d3d.video_overlay_active ? 1 : 0)
                          << " ovl=" << (lcs::ui_overlay::has_visible_overlay() ? 1 : 0)
                          << " blur=" << lcs::ui_overlay::menu_backdrop_blur()
                          << " gray_total=" << s_gray_frame_count
                          << (is_gray ? "  <-- GRAY_FRAME!" : "")
                          << "\n" << std::flush;
                if (pending_shot.empty() && (is_gray || pres_seq <= 3)) {
                    std::filesystem::create_directories("scratch");
                    pending_shot = "scratch/load_gray_p" + std::to_string(pres_seq) + ".bmp";
                }
            }
            if (!pending_shot.empty()) {
                std::vector<uint8_t> bgra(static_cast<size_t>(shot_w) * shot_h * 4);
                for (uint32_t y = 0; y < shot_h; ++y) {
                    const uint8_t* row = src_bytes + static_cast<size_t>(y) * pitch;
                    uint8_t* dst_row = bgra.data() + static_cast<size_t>(y) * shot_w * 4;
                    for (uint32_t x = 0; x < shot_w; ++x) {
                        dst_row[x * 4 + 0] = row[x * 4 + 2]; // B
                        dst_row[x * 4 + 1] = row[x * 4 + 1]; // G
                        dst_row[x * 4 + 2] = row[x * 4 + 0]; // R
                        dst_row[x * 4 + 3] = 255;
                    }
                }
                const D3D12_RANGE zero_w{0, 0};
                shot_rb->Unmap(0, &zero_w);

                BITMAPINFOHEADER bi{};
                bi.biSize = sizeof(BITMAPINFOHEADER);
                bi.biWidth = static_cast<LONG>(shot_w);
                bi.biHeight = -static_cast<LONG>(shot_h); // top-down
                bi.biPlanes = 1;
                bi.biBitCount = 32;
                bi.biCompression = BI_RGB;
                BITMAPFILEHEADER bmf{};
                bmf.bfType = 0x4D42;
                bmf.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
                bmf.bfSize = bmf.bfOffBits + static_cast<uint32_t>(bgra.size());
                std::ofstream ofs(pending_shot, std::ios::binary);
                if (ofs) {
                    ofs.write(reinterpret_cast<const char*>(&bmf), sizeof(bmf));
                    ofs.write(reinterpret_cast<const char*>(&bi), sizeof(bi));
                    ofs.write(reinterpret_cast<const char*>(bgra.data()), bgra.size());
                }
            } else {
                const D3D12_RANGE zero_w{0, 0};
                shot_rb->Unmap(0, &zero_w);
            }
        }
    }
}

void wait_d3d12_frame_latency() {
    if (!g_d3d.initialized || !g_d3d.frame_latency_waitable) return;
    // Wait up to 100ms before input sampling so DXGI never queues stale frames ahead of the CPU.
    WaitForSingleObjectEx(g_d3d.frame_latency_waitable, 100, TRUE);
}

void set_d3d12_video_frame(uint32_t width, uint32_t height, const void* rgba_pixels) {
    if (!g_d3d.initialized) return;
    if (width == 0 || height == 0 || !rgba_pixels) {
        clear_d3d12_video_frame();
        return;
    }
    g_d3d.video_width = width;
    g_d3d.video_height = height;
    g_d3d.video_overlay_active = true;
    upload_d3d12_texture(D3D12State::kVideoOverlayTexId, width, height, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, rgba_pixels);
}

void clear_d3d12_video_frame() {
    g_d3d.video_overlay_active = false;
    g_d3d.video_width = 0;
    g_d3d.video_height = 0;
    delete_d3d12_texture(D3D12State::kVideoOverlayTexId);
}

void set_d3d12_loading_bar(bool active, float progress) {
    g_d3d.loading_bar_active = active;
    g_d3d.loading_bar_progress = std::clamp(progress, 0.0f, 1.0f);
}

void present_d3d12_loading_bar(float progress) {
    set_d3d12_loading_bar(true, progress);
    if (!g_d3d.initialized || g_d3d.frame_recording || g_d3d.width < 64 || g_d3d.height < 64) {
        return;
    }
    begin_d3d12_frame();
    if (!g_d3d.frame_recording) return;
    constexpr float kBgColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    std::memcpy(g_d3d.last_clear_color, kBgColor, sizeof(kBgColor));
    g_d3d.command_list->ClearRenderTargetView(current_rtv(), kBgColor, 0, nullptr);
    g_d3d.cleared_this_frame = true;
    end_d3d12_frame_and_present(0);
}

void shutdown_d3d12() {
    if (!g_d3d.initialized && !g_d3d.device) return;

    wait_for_gpu();
    lcs::ui_overlay::shutdown();
    g_d3d.video_overlay_active = false;
    g_d3d.video_pso.Reset();
    g_d3d.ps2_scene_copy_tex.Reset();
    g_d3d.ps2_radiosity_tex.Reset();
    g_d3d.ps2_history_tex.Reset();
    g_d3d.ps2_rtv_heap.Reset();
    g_d3d.ps2_radiosity_pso.Reset();
    g_d3d.menu_blur_down_pso.Reset();
    g_d3d.menu_blur_up_pso.Reset();
    g_d3d.rain_droplet_pso.Reset();
    {
        std::lock_guard<std::mutex> lk(g_d3d.rain_droplets_mtx);
        g_d3d.rain_droplets_7f.clear();
    }
    g_d3d.ps2_composite_pso.Reset();
    g_d3d.ps2_scene_copy_srv_slot = 0;
    g_d3d.scene_color.Reset();
    g_d3d.scene_depth.Reset();
    g_d3d.scene_resolved.Reset();
    destroy_upscaler();
    g_d3d.scene_expected = false;
    g_d3d.scene_downscale_pso.Reset();
    g_d3d.exposure_pso.Reset();
    g_d3d.scene_srv_slot = 0;
    g_d3d.scene = {};
    g_d3d.scene_built_for = {};
    g_d3d.scene_open = false;
    g_d3d.ps2_radiosity_srv_slot = 0;
    g_d3d.ps2_history_srv_slot = 0;
    g_d3d.ps2_tex_width = 0;
    g_d3d.ps2_tex_height = 0;
    g_d3d.ps2_history_valid = false;
    g_d3d.pso_cache.clear();
    g_d3d.fast_pso_cache.fill({});
    g_d3d.fast_vao_cache.fill({});
    g_d3d.fast_state_pso_cache.fill({});
    g_d3d.srv_table_cache.clear();
    g_d3d.srv2_cache.fill({});
    g_d3d.persistent_srv_cursor = 0;
    g_d3d.need_persistent_srv_gc = false;
    g_d3d.cached_prog_id = 0;
    g_d3d.cached_prog_entry = nullptr;
    g_d3d.cached_bound_cb_addr = 0;
    g_d3d.raw_gpu_bufs.clear();
    g_d3d.tex_ptrs.clear();
    g_d3d.prog_ptrs.clear();
    g_d3d.ebo_bounds_cache.clear();
    g_d3d.converted_vb_cache.clear();
    if (!g_d3d.static_vram_chunks.empty()) {
        std::cout << "[D3D12] Static buffers: " << (g_d3d.static_vram_total_bytes >> 20) << " MB reserved, "
                  << (g_d3d.static_vram_used_bytes >> 20) << " MB in use, " << (g_d3d.static_vram_peak_bytes >> 20)
                  << " MB at most, " << (g_d3d.static_vram_reclaimed_bytes >> 20) << " MB reused after deletion, "
                  << g_d3d.static_vram_refusals << " refused\n";
    }
    g_d3d.static_vram_chunks.clear();
    g_d3d.static_vram_total_bytes = 0;
    g_d3d.retired_static_ranges.clear();
    g_d3d.static_vram_used_bytes = 0;
    g_d3d.static_vram_peak_bytes = 0;
    g_d3d.static_vram_reclaimed_bytes = 0;
    g_d3d.static_vram_refusals = 0;
    g_d3d.static_chunk_copy_dest_mask = 0;
    g_d3d.static_chunk_over64_dirty = false;
    g_d3d.programs.clear();
    g_d3d.textures.clear();
    g_d3d.pending_texture_uploads.clear();
    g_d3d.async_textures.clear();
    g_d3d.free_cpu_srv_slots.clear();
    for (auto& v : g_d3d.retired_resources) v.clear();
    for (auto& v : g_d3d.retired_color_textures) v.clear();
    if (g_async_vram_releaser_active.load(std::memory_order_acquire)) {
        async_vram_releaser().drain();
    }
    lcs::graphics::TexturePipeline::instance().set_resource_hooks(nullptr, nullptr);
    {
        std::lock_guard<std::mutex> lk(g_tex_pool.mtx);
        g_tex_pool.free.clear();
        g_tex_pool.bytes = 0;
    }
    shader_cache().print_stats();
    {
        const auto& pc = g_tex_pool_counters;
        if (pc.created.load() > 0) {
            std::cout << "[D3D12] Texture pool: " << pc.reused.load() << " reused, " << pc.created.load() << " created ("
                      << (pc.create_ns.load() / 1000000ULL) << " ms), " << pc.dropped.load() << " dropped\n" << std::flush;
        }
    }
    g_tex_heaps.clear();
    for (auto& v : g_d3d.retired_srv_slots) v.clear();

    if (g_d3d.upload_ring && g_d3d.upload_ring_mapped) {
        g_d3d.upload_ring->Unmap(0, nullptr);
        g_d3d.upload_ring_mapped = nullptr;
    }
    g_d3d.upload_ring.Reset();

    g_d3d.fence_event.reset();
    g_d3d.fence.Reset();
    g_d3d.command_list.Reset();
    for (auto& alloc : g_d3d.command_allocators) alloc.Reset();
    g_d3d.depth_stencil.Reset();
    for (auto& rt : g_d3d.render_targets) rt.Reset();
    g_d3d.root_signature.Reset();
    g_d3d.gpu_srv_heap.Reset();
    g_d3d.cpu_srv_heap.Reset();
    g_d3d.dsv_heap.Reset();
    g_d3d.rtv_heap.Reset();
    if (g_d3d.frame_latency_waitable) {
        CloseHandle(g_d3d.frame_latency_waitable);
        g_d3d.frame_latency_waitable = nullptr;
    }
    g_d3d.swap_chain.Reset();
    g_d3d.command_queue.Reset();
    g_d3d.device.Reset();
    g_d3d.factory.Reset();

    g_d3d.initialized = false;
    g_d3d.frame_recording = false;
}

bool is_d3d12_initialized() {
    return g_d3d.initialized;
}

bool is_d3d12_device_lost() { return g_d3d.device_lost; }

void set_d3d12_screenshot_request(const char* filepath) {
    if (!filepath || !*filepath) return;
    g_d3d.screenshot_path = filepath;
}

} // namespace lcs::graphics::d3d12

#endif
