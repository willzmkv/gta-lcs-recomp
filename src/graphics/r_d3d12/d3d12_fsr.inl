// FSR 3.1 / 4.1 on Direct3D 12, as vulkan_fsr.cpp does it on Vulkan: the 3D scene is drawn smaller than the window and
// rebuilt at its size from this frame and the ones before. fsr/scene_motion.h works out how everything moved; here are the
// pictures, the passes and AMD's library. Included once, by d3d12_backend.cpp (it uses that file's state).

namespace lcs::graphics::d3d12 {

namespace {

constexpr DXGI_FORMAT kMotionFormat = DXGI_FORMAT_R16G16_FLOAT;
constexpr DXGI_FORMAT kDepthCopyFormat = DXGI_FORMAT_R32_FLOAT;
constexpr D3D12_RESOURCE_STATES kSampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES kComputeRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES kDrawn = D3D12_RESOURCE_STATE_RENDER_TARGET;
constexpr D3D12_RESOURCE_STATES kUnordered = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

// Also what a frame the upscaler could not take is shown with.
constexpr const char* kEnlargePS = R"(
    Texture2D scene_tex : register(t0);
    SamplerState lin_clamp : register(s0);
    struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
    float4 main(VSOut i) : SV_TARGET { return float4(scene_tex.SampleLevel(lin_clamp, i.uv, 0.0f).rgb, 1.0f); }
)";

// A draw of the scene to repeat with its own motion.
struct MoverDraw {
    int32_t index = -1; // in SceneMotion
    bool skinned = false;
    D3D12_PRIMITIVE_TOPOLOGY topology{};
    DXGI_FORMAT formats[3]{};
    D3D12_VERTEX_BUFFER_VIEW vertices[3]{}; // position, bones, weights
    D3D12_INDEX_BUFFER_VIEW indices{};      // empty: not indexed
    uint32_t count = 0, first = 0;
    int32_t base_vertex = 0;
    uint64_t frame_seq = 0; // the data may be in the frame's upload ring, which a split starts over
};

struct MoverPso {
    uint64_t key = 0;
    ComPtr<ID3D12PipelineState> pso;
};

struct UpscalerState {
    ffxCreateBackendDX12Desc backend{};
    std::unique_ptr<fsr::Upscaler> library; // made at the first question about it
    fsr::SceneMotion motion;
    std::vector<MoverDraw> movers;
    uint32_t width = 0, height = 0; // of the scene
    ComPtr<ID3D12Resource> motion_vectors, depth, output; // at rest: render target, render target, unordered access
    uint32_t scene_depth_slot = 0, depth_slot = 0, output_slot = 0; // shader resource views
    ComPtr<ID3D12PipelineState> camera_pso, depth_pso, enlarge_pso;
    std::vector<MoverPso> mover_psos;
    bool depth_kept = false;       // `depth` has this frame's already
    fsr::SkinnedConstants skinned; // too large for the stack of a guest thread
    uint64_t frame = 0, last_frame = 0; // last_frame: that was upscaled
};
UpscalerState g_fsr;

bool fsr_switch(const char* name) {
    const char* e = std::getenv(name);
    return e && *e && *e != '0';
}

void scene_barrier(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    g_d3d.command_list->ResourceBarrier(1, &b);
}

D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle(uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_d3d.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(slot) * g_d3d.rtv_descriptor_size;
    return h;
}
constexpr uint32_t kMotionRtvSlot = kFrameCount + 1, kDepthRtvSlot = kFrameCount + 2;

bool take_srv_slot(uint32_t& slot) {
    if (slot != 0) return true;
    if (!g_d3d.free_cpu_srv_slots.empty()) {
        slot = g_d3d.free_cpu_srv_slots.back();
        g_d3d.free_cpu_srv_slots.pop_back();
    } else if (g_d3d.next_cpu_srv_slot < kMaxCpuTextures) {
        slot = g_d3d.next_cpu_srv_slot++;
    }
    return slot != 0;
}

constexpr uint32_t kUpscaleTables = 4; // that one frame's passes take

// t0 and the clamped trilinear sampler. The caller made sure the frame has the tables left.
void bind_scene_picture(uint32_t cpu_slot) {
    uint32_t& cursor = g_d3d.srv_cursors[g_d3d.frame_index];
    const uint32_t table = kPersistentSrvSlots + g_d3d.frame_index * kSrvPerFrame + cursor;
    cursor += kMaxSamplers;
    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        g_d3d.device->CopyDescriptorsSimple(1, gpu_srv_cpu_handle(table + i), cpu_srv_handle(i == 0 ? cpu_slot : 0),
                                            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    g_d3d.command_list->SetGraphicsRootDescriptorTable(1, gpu_srv_gpu_handle(table));
    D3D12_GPU_DESCRIPTOR_HANDLE samplers = g_d3d.sampler_heap->GetGPUDescriptorHandleForHeapStart();
    samplers.ptr += static_cast<UINT64>((1u * 3u + 1u) * 8u) * g_d3d.sampler_descriptor_size; // clamp, clamp
    g_d3d.command_list->SetGraphicsRootDescriptorTable(2, samplers);
}

void draw_scene_pass(D3D12_CPU_DESCRIPTOR_HANDLE target, uint32_t width, uint32_t height, ID3D12PipelineState* pso, uint32_t cpu_slot,
                     D3D12_GPU_VIRTUAL_ADDRESS constants) {
    const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const D3D12_RECT sc{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    g_d3d.command_list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    g_d3d.command_list->RSSetViewports(1, &vp);
    g_d3d.command_list->RSSetScissorRects(1, &sc);
    g_d3d.command_list->SetPipelineState(pso);
    g_d3d.command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    if (constants) g_d3d.command_list->SetGraphicsRootConstantBufferView(0, constants);
    bind_scene_picture(cpu_slot);
    g_d3d.command_list->DrawInstanced(4, 1, 0, 0);
}

// The HLSL type a vertex attribute of the format is read as.
const char* shader_type(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R16G16_SINT:
        case DXGI_FORMAT_R16G16B16A16_SINT:
        case DXGI_FORMAT_R8G8B8A8_SINT: return "int4";
        case DXGI_FORMAT_R16G16_UINT:
        case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R8G8B8A8_UINT: return "uint4";
        default: return "float4";
    }
}

ID3D12PipelineState* mover_pso(const MoverDraw& m) {
    const uint32_t n = m.skinned ? 3u : 1u;
    uint64_t key = n;
    for (uint32_t i = 0; i < n; ++i) key = (key << 8) | static_cast<uint64_t>(m.formats[i]);
    for (const MoverPso& p : g_fsr.mover_psos)
        if (p.key == key) return p.pso.Get();
    g_fsr.mover_psos.push_back({key, nullptr}); // stays empty when it fails: not tried again
    std::string vs = "#define ATTR(n)\n#define POSITION_T " + std::string(shader_type(m.formats[0])) + "\n";
    if (m.skinned) {
        vs += "#define BONES_T " + std::string(shader_type(m.formats[1])) + "\n";
        vs += "#define WEIGHTS_T " + std::string(shader_type(m.formats[2])) + "\n";
    }
    vs += fsr::kMoverVS;
    ComPtr<ID3DBlob> vs_code, ps_code, err;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    if (FAILED(D3DCompile(vs.data(), vs.size(), nullptr, nullptr, nullptr, "main", "vs_5_0", flags, 0, &vs_code, &err)) ||
        FAILED(D3DCompile(fsr::kMoverPS, std::strlen(fsr::kMoverPS), nullptr, nullptr, nullptr, "main", "ps_5_0", flags, 0, &ps_code, &err))) {
        std::cerr << "[D3D12] FSR mover shader error: " << (err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown") << "\n";
        return nullptr;
    }
    D3D12_INPUT_ELEMENT_DESC elements[3]{};
    for (uint32_t i = 0; i < n; ++i) elements[i] = {"TEXCOORD", i, m.formats[i], i, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = g_d3d.root_signature.Get();
    desc.VS = {vs_code->GetBufferPointer(), vs_code->GetBufferSize()};
    desc.PS = {ps_code->GetBufferPointer(), ps_code->GetBufferSize()};
    desc.InputLayout = {elements, n};
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = kMotionFormat;
    desc.SampleDesc.Count = 1;
    if (FAILED(g_d3d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&g_fsr.mover_psos.back().pso)))) {
        std::cerr << "[D3D12] FSR: a pipeline for moving meshes could not be made\n";
        return nullptr;
    }
    return g_fsr.mover_psos.back().pso.Get();
}

// Into the motion vectors the camera pass has just drawn, with its depth picture still bound.
void draw_movers() {
    const fsr::CameraConstants& c = g_fsr.motion.camera();
    const D3D12_VIEWPORT vp{c.view[0] + c.jitter[0], c.view[1] + c.jitter[1], c.view[2], c.view[3], 0.0f, 1.0f};
    g_d3d.command_list->RSSetViewports(1, &vp);
    uint32_t drawn = 0;
    ID3D12PipelineState* bound = nullptr;
    for (const MoverDraw& m : g_fsr.movers) {
        if (m.frame_seq != g_d3d.frame_seq) continue;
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
        ID3D12PipelineState* pso = mover_pso(m);
        UploadAllocation cb;
        if (!pso || !alloc_upload_slice((bytes + 255u) & ~size_t{255u}, 256, cb)) continue;
        std::memcpy(cb.cpu_ptr, constants, bytes);
        if (pso != bound) g_d3d.command_list->SetPipelineState(bound = pso);
        g_d3d.command_list->SetGraphicsRootConstantBufferView(0, cb.gpu_addr);
        g_d3d.command_list->IASetPrimitiveTopology(m.topology);
        g_d3d.command_list->IASetVertexBuffers(0, m.skinned ? 3u : 1u, m.vertices);
        if (m.indices.BufferLocation) {
            g_d3d.command_list->IASetIndexBuffer(&m.indices);
            g_d3d.command_list->DrawIndexedInstanced(m.count, 1, m.first, m.base_vertex, 0);
        } else {
            g_d3d.command_list->DrawInstanced(m.count, 1, m.first, 0);
        }
        ++drawn;
    }
    static const bool s_trace = fsr_switch("LCS_FSR_TRACE");
    if (s_trace && g_fsr.frame % 120 == 0) {
        const fsr::Lens& l = g_fsr.motion.lens();
        std::cerr << "[FSR] frame " << g_fsr.frame << ": " << g_fsr.movers.size() << " meshes that can move, " << drawn << " moved; near "
                  << l.near_m << " far " << l.far_m << " fov " << l.fov_y << (g_fsr.motion.cut() ? "; cut" : "") << "\n";
    }
}

void copy_scene_depth() {
    scene_barrier(g_d3d.scene_depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, kSampled);
    draw_scene_pass(rtv_handle(kDepthRtvSlot), g_fsr.width, g_fsr.height, g_fsr.depth_pso.Get(), g_fsr.scene_depth_slot, 0);
    scene_barrier(g_d3d.scene_depth.Get(), kSampled, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    g_fsr.depth_kept = true;
}

// The motion vectors, the depth and the upscaling, into g_fsr.output.
bool record_upscale(const UploadAllocation& cb) {
    if (!g_fsr.motion.finish()) return false;
    fsr::UpscaleDesc d;
    d.version = g_d3d.scene.upscaler == 4 ? fsr::Version::Fsr4 : fsr::Version::Fsr3;
    d.renderWidth = g_fsr.width;
    d.renderHeight = g_fsr.height;
    d.outputWidth = g_d3d.width;
    d.outputHeight = g_d3d.height;
    d.jitterX = g_fsr.motion.jitter().x;
    d.jitterY = g_fsr.motion.jitter().y;
    d.sharpness = g_d3d.upscaler_sharpness;
    d.cameraNear = g_fsr.motion.lens().near_m;
    d.cameraFar = g_fsr.motion.lens().far_m;
    d.cameraFovY = g_fsr.motion.lens().fov_y;
    d.reset = g_fsr.motion.cut() || g_fsr.last_frame + 1 != g_fsr.frame;
    static const bool s_debug_view = fsr_switch("LCS_FSR_VIEW");
    d.debugView = s_debug_view;
    if (!g_fsr.library->prepare(d, [] { wait_for_gpu(); })) return false;

    if (!g_fsr.depth_kept) copy_scene_depth();
    ID3D12Resource *color = g_d3d.scene_color.Get(), *depth = g_fsr.depth.Get(), *motion = g_fsr.motion_vectors.Get();
    scene_barrier(depth, kDrawn, kSampled);
    std::memcpy(cb.cpu_ptr, &g_fsr.motion.camera(), sizeof(fsr::CameraConstants));
    draw_scene_pass(rtv_handle(kMotionRtvSlot), g_fsr.width, g_fsr.height, g_fsr.camera_pso.Get(), g_fsr.depth_slot, cb.gpu_addr);
    draw_movers();
    scene_barrier(depth, kSampled, kComputeRead);
    scene_barrier(motion, kDrawn, kComputeRead);
    scene_barrier(color, kDrawn, kComputeRead);

    d.frameMs = g_fsr.motion.end();
    const bool ok = g_fsr.library->record(g_d3d.command_list.Get(), d, ffxApiGetResourceDX12(color, FFX_API_RESOURCE_STATE_COMPUTE_READ),
                                          ffxApiGetResourceDX12(depth, FFX_API_RESOURCE_STATE_COMPUTE_READ),
                                          ffxApiGetResourceDX12(motion, FFX_API_RESOURCE_STATE_COMPUTE_READ),
                                          ffxApiGetResourceDX12(g_fsr.output.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS));
    // The library binds its own.
    ID3D12DescriptorHeap* heaps[] = {g_d3d.gpu_srv_heap.Get(), g_d3d.sampler_heap.Get()};
    g_d3d.command_list->SetDescriptorHeaps(2, heaps);
    g_d3d.command_list->SetGraphicsRootSignature(g_d3d.root_signature.Get());
    scene_barrier(depth, kComputeRead, kDrawn);
    scene_barrier(motion, kComputeRead, kDrawn);
    scene_barrier(color, kComputeRead, kDrawn);
    if (ok) g_fsr.last_frame = g_fsr.frame;
    return ok;
}

// The game's drawing goes on after a pass of ours.
void resume_game_drawing() {
    apply_current_render_targets();
    reset_draw_state_cache(false);
    emit_viewport(g_d3d.current_viewport);
    emit_scissor(g_d3d.current_scissor);
}

bool reserve_upscale_tables() {
    if (g_d3d.srv_cursors[g_d3d.frame_index] + kUpscaleTables * kMaxSamplers > kSrvPerFrame) split_command_list_and_wait();
    return g_d3d.srv_cursors[g_d3d.frame_index] + kUpscaleTables * kMaxSamplers <= kSrvPerFrame;
}

// The game clears the depth before its HUD, with the scene still open.
void keep_scene_depth() {
    if (g_fsr.depth_kept || !g_fsr.motion.has_camera() || !reserve_upscale_tables()) return; // (no camera: the clear a frame begins with)
    copy_scene_depth();
    resume_game_drawing();
}

void begin_upscaler_scene() {
    ++g_fsr.frame;
    g_fsr.depth_kept = false;
    g_fsr.movers.clear();
    g_fsr.motion.begin(g_fsr.width, g_fsr.height, g_d3d.scene.quality);
    g_d3d.scene_jitter = g_fsr.motion.jitter();
}

void retire_upscaler_targets() {
    for (ComPtr<ID3D12Resource>* res : {std::addressof(g_fsr.motion_vectors), std::addressof(g_fsr.depth), std::addressof(g_fsr.output)}) {
        if (*res) g_d3d.retired_resources[g_d3d.frame_index].push_back(std::move(*res));
        res->Reset();
    }
    g_fsr.movers.clear();
    g_d3d.scene_scale_x = g_d3d.scene_scale_y = 1.0f;
    g_d3d.scene_jitter = {};
}

void destroy_upscaler() { // the graphics card is idle
    if (g_fsr.library) g_fsr.library->destroy();
    g_fsr.library.reset();
    g_fsr.motion_vectors.Reset();
    g_fsr.depth.Reset();
    g_fsr.output.Reset();
    g_fsr.camera_pso.Reset();
    g_fsr.depth_pso.Reset();
    g_fsr.enlarge_pso.Reset();
    g_fsr.mover_psos.clear();
    g_fsr.movers.clear();
    g_fsr.scene_depth_slot = g_fsr.depth_slot = g_fsr.output_slot = 0;
}

bool create_upscaler_targets(const gfx::SceneQuality& q) {
    if (!d3d12_upscaler_available(static_cast<int>(q.upscaler))) {
        std::cout << "[D3D12] FSR " << (q.upscaler == 4 ? "4.1" : "3.1") << " is not available here: the scene is drawn without it.\n" << std::flush;
        return false;
    }
    const uint32_t w = fsr::render_size(g_d3d.width, q.quality), h = fsr::render_size(g_d3d.height, q.quality);
    if (!take_srv_slot(g_d3d.scene_srv_slot) || !take_srv_slot(g_fsr.scene_depth_slot) || !take_srv_slot(g_fsr.depth_slot) ||
        !take_srv_slot(g_fsr.output_slot) || !create_fullscreen_pso(fsr::kCameraMotionPS, "FSR motion", g_fsr.camera_pso, kMotionFormat) ||
        !create_fullscreen_pso(fsr::kDepthCopyPS, "FSR depth", g_fsr.depth_pso, kDepthCopyFormat) ||
        !create_fullscreen_pso(kEnlargePS, "FSR picture", g_fsr.enlarge_pso)) {
        return false;
    }
    g_d3d.scene_color = create_scene_image(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kDrawn);
    g_d3d.scene_depth = create_scene_image(w, h, DXGI_FORMAT_R24G8_TYPELESS, 1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                           D3D12_RESOURCE_STATE_DEPTH_WRITE);
    g_fsr.motion_vectors = create_scene_image(w, h, kMotionFormat, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kDrawn);
    g_fsr.depth = create_scene_image(w, h, kDepthCopyFormat, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kDrawn);
    g_fsr.output = create_scene_image(g_d3d.width, g_d3d.height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                      kUnordered);
    if (!g_d3d.scene_color || !g_d3d.scene_depth || !g_fsr.motion_vectors || !g_fsr.depth || !g_fsr.output) {
        std::cerr << "[D3D12] No memory for FSR's pictures.\n";
        return false;
    }
    g_d3d.device->CreateRenderTargetView(g_d3d.scene_color.Get(), nullptr, rtv_handle(kFrameCount));
    g_d3d.device->CreateRenderTargetView(g_fsr.motion_vectors.Get(), nullptr, rtv_handle(kMotionRtvSlot));
    g_d3d.device->CreateRenderTargetView(g_fsr.depth.Get(), nullptr, rtv_handle(kDepthRtvSlot));
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    g_d3d.device->CreateDepthStencilView(g_d3d.scene_depth.Get(), &dsv, dsv_handle(kSceneDsvSlot));
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    g_d3d.device->CreateShaderResourceView(g_d3d.scene_depth.Get(), &srv, cpu_srv_handle(g_fsr.scene_depth_slot));
    g_d3d.device->CreateShaderResourceView(g_fsr.depth.Get(), nullptr, cpu_srv_handle(g_fsr.depth_slot));
    g_d3d.device->CreateShaderResourceView(g_d3d.scene_color.Get(), nullptr, cpu_srv_handle(g_d3d.scene_srv_slot));
    g_d3d.device->CreateShaderResourceView(g_fsr.output.Get(), nullptr, cpu_srv_handle(g_fsr.output_slot));

    wait_for_gpu(); // no frame reads the samplers that change
    write_samplers(true, fsr::mip_bias(q.quality));
    g_fsr.width = w;
    g_fsr.height = h;
    g_d3d.scene_scale_x = static_cast<float>(w) / static_cast<float>(g_d3d.width);
    g_d3d.scene_scale_y = static_cast<float>(h) / static_cast<float>(g_d3d.height);
    g_fsr.motion.forget();
    std::cout << "[D3D12] Scene: FSR " << (q.upscaler == 4 ? "4.1" : "3.1") << ", " << w << "x" << h << " to " << g_d3d.width << "x"
              << g_d3d.height << "\n" << std::flush;
    return true;
}

// In place of the reduction at the end of the scene: from here on, frame buffer 0 is the back buffer.
void upscale_scene() {
    const bool tables = reserve_upscale_tables();
    UploadAllocation cb;
    const bool room = tables && alloc_frame_upload(256, 256, cb);
    g_d3d.scene_expected = g_fsr.motion.has_camera();
    const bool upscaled = room && record_upscale(cb);
    g_d3d.scene_open = false;
    if (!tables) return;
    ID3D12Resource* picture = upscaled ? g_fsr.output.Get() : g_d3d.scene_color.Get();
    const D3D12_RESOURCE_STATES rest = upscaled ? kUnordered : kDrawn;
    scene_barrier(picture, rest, kSampled);
    draw_scene_pass(current_rtv(), g_d3d.width, g_d3d.height, g_fsr.enlarge_pso.Get(), upscaled ? g_fsr.output_slot : g_d3d.scene_srv_slot, 0);
    scene_barrier(picture, kSampled, rest);
}

} // namespace

bool d3d12_upscaler_available(int upscaler) {
    if (!g_d3d.initialized || (upscaler != 3 && upscaler != 4)) return false;
    if (!g_fsr.library) {
        g_fsr.backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
        g_fsr.backend.device = g_d3d.device.Get();
        g_fsr.library = std::make_unique<fsr::Upscaler>(L"amd_fidelityfx_loader_dx12.dll", g_d3d.device.Get(), &g_fsr.backend.header);
    }
    return g_fsr.library->available(upscaler == 4 ? fsr::Version::Fsr4 : fsr::Version::Fsr3);
}

} // namespace lcs::graphics::d3d12
