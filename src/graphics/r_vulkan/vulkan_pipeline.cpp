#if defined(LCS_ENABLE_VULKAN)

#include "vulkan_internal.h"

#include <shaderc/shaderc.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>

namespace lcs::graphics::vulkan {

namespace {

uint64_t fnv1a_64(const std::string& s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

std::string inject_vk_locations_in_vs(const std::string& hlsl) {
    // Annotate struct VSInput members with [[vk::location(N)]] matching ": ATTR<N>;"
    static const std::regex kAttrRe(R"(([ \t]+)([^\r\n;]+:[ \t]*ATTR(\d+)[ \t]*;))");
    return std::regex_replace(hlsl, kAttrRe, "$1[[vk::location($3)]] $2");
}

bool compile_hlsl_to_spirv(const std::string& source,
                           shaderc_shader_kind kind,
                           const char* entry_point,
                           const std::string& label,
                           std::vector<uint32_t>& out_spv) {
    static const bool use_cache = []() {
        const char* env = std::getenv("LCS_SHADER_CACHE");
        return !(env && env[0] == '0');
    }();

    const uint64_t hash = fnv1a_64(source + "|" + entry_point + "|vk13_v1");
    char hex[32]{};
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(hash));
    const std::filesystem::path cache_dir = "scratch/vk_shader_cache";
    const std::filesystem::path cache_path = cache_dir / (std::string(hex) + ".spv");

    if (use_cache && std::filesystem::is_regular_file(cache_path)) {
        std::ifstream ifs(cache_path, std::ios::binary | std::ios::ate);
        if (ifs) {
            const auto sz = ifs.tellg();
            if (sz > 0 && (sz % 4) == 0) {
                out_spv.resize(static_cast<size_t>(sz) / 4);
                ifs.seekg(0);
                if (ifs.read(reinterpret_cast<char*>(out_spv.data()), sz)) {
                    return true;
                }
            }
        }
    }

    shaderc::Compiler compiler;
    shaderc::CompileOptions opts;
    opts.SetSourceLanguage(shaderc_source_language_hlsl);
    opts.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
    opts.SetOptimizationLevel(shaderc_optimization_level_performance);
    opts.SetHlslOffsets(true);
    opts.SetAutoMapLocations(true);
    opts.SetAutoBindUniforms(true);
    opts.SetBindingBase(shaderc_uniform_kind_buffer, 0);
    opts.SetBindingBase(shaderc_uniform_kind_texture, 2);
    opts.SetBindingBase(shaderc_uniform_kind_sampler, 10);

    shaderc::SpvCompilationResult res = compiler.CompileGlslToSpv(
        source.data(), source.size(), kind, label.c_str(), entry_point, opts);
    if (res.GetCompilationStatus() != shaderc_compilation_status_success) {
        std::cerr << "[Vulkan] shaderc HLSL->SPIR-V failed for " << label << " (" << entry_point << "):\n"
                  << res.GetErrorMessage() << "\n";
        return false;
    }

    out_spv.assign(res.cbegin(), res.cend());

    if (use_cache && !out_spv.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(cache_dir, ec);
        std::ofstream ofs(cache_path, std::ios::binary);
        if (ofs) {
            ofs.write(reinterpret_cast<const char*>(out_spv.data()),
                      static_cast<std::streamsize>(out_spv.size() * sizeof(uint32_t)));
        }
    }
    return true;
}

VkShaderModule create_shader_module(const std::vector<uint32_t>& spv) {
    if (spv.empty() || !g_vk.device) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = spv.size() * sizeof(uint32_t);
    ci.pCode = spv.data();
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g_vk.device, &ci, nullptr, &mod) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return mod;
}

VkBlendFactor gl_to_vk_blend_factor(uint32_t gl) {
    switch (gl) {
        case 0x0000: return VK_BLEND_FACTOR_ZERO;
        case 0x0001: return VK_BLEND_FACTOR_ONE;
        case 0x0300: return VK_BLEND_FACTOR_SRC_COLOR;
        case 0x0301: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 0x0302: return VK_BLEND_FACTOR_SRC_ALPHA;
        case 0x0303: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 0x0304: return VK_BLEND_FACTOR_DST_ALPHA;
        case 0x0305: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 0x0306: return VK_BLEND_FACTOR_DST_COLOR;
        case 0x0307: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 0x0308: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        default:     return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp gl_to_vk_blend_op(uint32_t gl) {
    switch (gl) {
        case 0x8006: return VK_BLEND_OP_ADD;
        case 0x800A: return VK_BLEND_OP_SUBTRACT;
        case 0x800B: return VK_BLEND_OP_REVERSE_SUBTRACT;
        case 0x8007: return VK_BLEND_OP_MIN;
        case 0x8008: return VK_BLEND_OP_MAX;
        default:     return VK_BLEND_OP_ADD;
    }
}

VkCompareOp gl_to_vk_compare_op(uint32_t gl) {
    switch (gl) {
        case 0x0200: return VK_COMPARE_OP_NEVER;
        case 0x0201: return VK_COMPARE_OP_LESS;
        case 0x0202: return VK_COMPARE_OP_EQUAL;
        case 0x0203: return VK_COMPARE_OP_LESS_OR_EQUAL;
        case 0x0204: return VK_COMPARE_OP_GREATER;
        case 0x0205: return VK_COMPARE_OP_NOT_EQUAL;
        case 0x0206: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case 0x0207: return VK_COMPARE_OP_ALWAYS;
        default:     return VK_COMPARE_OP_LESS;
    }
}

VkStencilOp gl_to_vk_stencil_op(uint32_t gl) {
    switch (gl) {
        case 0x0000: return VK_STENCIL_OP_ZERO;
        case 0x1E00: return VK_STENCIL_OP_KEEP;
        case 0x1E01: return VK_STENCIL_OP_REPLACE;
        case 0x1E02: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case 0x1E03: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case 0x150A: return VK_STENCIL_OP_INVERT;
        case 0x8507: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case 0x8508: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
        default:     return VK_STENCIL_OP_KEEP;
    }
}

uint64_t hash_render_state(const VulkanRenderState& s) {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ULL; };
    mix(s.blend_enabled);
    mix(s.blend_src_rgb);
    mix(s.blend_dst_rgb);
    mix(s.blend_src_alpha);
    mix(s.blend_dst_alpha);
    mix(s.blend_eq_rgb);
    mix(s.blend_eq_alpha);
    mix(s.depth_test);
    mix(s.depth_write);
    mix(s.depth_func);
    mix(s.polygon_offset_fill);
    mix(s.stencil_enable);
    mix(s.stencil_func);
    mix(s.stencil_read_mask);
    mix(s.stencil_write_mask);
    mix(s.stencil_sfail);
    mix(s.stencil_zfail);
    mix(s.stencil_zpass);
    mix(s.cull_enabled);
    mix(s.cull_mode);
    mix(s.front_face);
    mix(s.color_mask);
    return h;
}

} // namespace

bool create_shared_pipeline_layout() {
    // Bindings:
    //   0: Dynamic UBO b0 (GLUniforms)
    //   1: UBO b1 (PCColorGradeCB, uploaded once per frame)
    //   2..9: Sampled images t0..t7
    //   10..17: Samplers s0..s7
    std::array<VkDescriptorSetLayoutBinding, 18> bindings{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    for (uint32_t i = 0; i < kMaxSamplers; ++i) {
        bindings[2 + i].binding = 2 + i;
        bindings[2 + i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        bindings[2 + i].descriptorCount = 1;
        bindings[2 + i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;

        bindings[10 + i].binding = 10 + i;
        bindings[10 + i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        bindings[10 + i].descriptorCount = 1;
        bindings[10 + i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    }

    VkDescriptorSetLayoutCreateInfo dsl_ci{};
    dsl_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_ci.bindingCount = static_cast<uint32_t>(bindings.size());
    dsl_ci.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(g_vk.device, &dsl_ci, nullptr, &g_vk.desc_set_layout) != VK_SUCCESS) {
        std::cerr << "[Vulkan] vkCreateDescriptorSetLayout failed.\n";
        return false;
    }

    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_ci.setLayoutCount = 1;
    pl_ci.pSetLayouts = &g_vk.desc_set_layout;
    if (vkCreatePipelineLayout(g_vk.device, &pl_ci, nullptr, &g_vk.pipeline_layout) != VK_SUCCESS) {
        std::cerr << "[Vulkan] vkCreatePipelineLayout failed.\n";
        return false;
    }

    VkPipelineCacheCreateInfo pc_ci{};
    pc_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    vkCreatePipelineCache(g_vk.device, &pc_ci, nullptr, &g_vk.pipeline_cache);
    return true;
}

void destroy_shared_pipeline_layout() {
    if (!g_vk.device) return;
    if (g_vk.pipeline_cache) {
        vkDestroyPipelineCache(g_vk.device, g_vk.pipeline_cache, nullptr);
        g_vk.pipeline_cache = VK_NULL_HANDLE;
    }
    if (g_vk.pipeline_layout) {
        vkDestroyPipelineLayout(g_vk.device, g_vk.pipeline_layout, nullptr);
        g_vk.pipeline_layout = VK_NULL_HANDLE;
    }
    if (g_vk.desc_set_layout) {
        vkDestroyDescriptorSetLayout(g_vk.device, g_vk.desc_set_layout, nullptr);
        g_vk.desc_set_layout = VK_NULL_HANDLE;
    }
}

bool register_vulkan_program(uint32_t prog_id, const TranslatedProgramHLSL& translated) {
    if (!g_vk.initialized || !g_vk.device) return false;

    unregister_vulkan_program(prog_id);

    const std::string vs_src = inject_vk_locations_in_vs(translated.vs_hlsl);
    const std::string& ps_src = translated.ps_hlsl;

    std::vector<uint32_t> vs_spv, ps_spv;
    const std::string vs_label = "prog_" + std::to_string(prog_id) + "_vs.hlsl";
    const std::string ps_label = "prog_" + std::to_string(prog_id) + "_ps.hlsl";

    if (!compile_hlsl_to_spirv(vs_src, shaderc_vertex_shader, "main", vs_label, vs_spv)) {
        return false;
    }
    if (!compile_hlsl_to_spirv(ps_src, shaderc_fragment_shader, "main", ps_label, ps_spv)) {
        return false;
    }

    VulkanProgram prog{};
    prog.id = prog_id;
    prog.vs_module = create_shader_module(vs_spv);
    prog.ps_module = create_shader_module(ps_spv);
    prog.attribs = translated.attribs;
    prog.cbuffer_size = std::max<uint32_t>(256u, translated.cbuffer_size);
    prog.vs_preprocessed = translated.vs_preprocessed;
    prog.fs_preprocessed = translated.fs_preprocessed;
    prog.bound_attribs = translated.bound_attribs;
    prog.attrib_mask = 0;
    for (const auto& a : prog.attribs) {
        if (a.location >= 0 && a.location < 16) {
            prog.attrib_mask |= (1u << static_cast<uint32_t>(a.location));
        }
    }
    prog.valid = (prog.vs_module != VK_NULL_HANDLE && prog.ps_module != VK_NULL_HANDLE);
    if (!prog.valid) {
        if (prog.vs_module) vkDestroyShaderModule(g_vk.device, prog.vs_module, nullptr);
        if (prog.ps_module) vkDestroyShaderModule(g_vk.device, prog.ps_module, nullptr);
        return false;
    }

    auto& stored = g_vk.programs[prog_id];
    stored = std::move(prog);
    if (prog_id < kDenseIdLimit) {
        if (prog_id >= g_vk.prog_ptrs.size()) {
            g_vk.prog_ptrs.resize(static_cast<size_t>(prog_id) + 64, nullptr);
        }
        g_vk.prog_ptrs[prog_id] = &stored;
    }
    return true;
}

void unregister_vulkan_program(uint32_t prog_id) {
    if (!g_vk.device) return;
    if (prog_id < g_vk.prog_ptrs.size()) {
        g_vk.prog_ptrs[prog_id] = nullptr;
    }
    auto it = g_vk.programs.find(prog_id);
    if (it != g_vk.programs.end()) {
        vkDeviceWaitIdle(g_vk.device);
        for (auto pit = g_vk.pipelines.begin(); pit != g_vk.pipelines.end();) {
            if (pit->first.prog_id == prog_id) {
                vkDestroyPipeline(g_vk.device, pit->second, nullptr);
                pit = g_vk.pipelines.erase(pit);
            } else {
                ++pit;
            }
        }
        if (it->second.vs_module) vkDestroyShaderModule(g_vk.device, it->second.vs_module, nullptr);
        if (it->second.ps_module) vkDestroyShaderModule(g_vk.device, it->second.ps_module, nullptr);
        for (auto& [mk, sm] : it->second.vs_variants) {
            if (sm) vkDestroyShaderModule(g_vk.device, sm, nullptr);
        }
        g_vk.programs.erase(it);
        g_vk.last_pipe_valid = false;
    }
}

static VkShaderModule get_or_compile_vs_variant(VulkanProgram& prog, uint32_t sint_mask, uint32_t uint_mask) {
    if (sint_mask == 0 && uint_mask == 0) {
        return prog.vs_module;
    }
    const uint64_t mkey = (static_cast<uint64_t>(sint_mask) << 32) | uint_mask;
    auto it = prog.vs_variants.find(mkey);
    if (it != prog.vs_variants.end()) {
        return it->second;
    }
    TranslatedProgramHLSL var = translate_program_to_hlsl(
        prog.vs_preprocessed, prog.fs_preprocessed, prog.bound_attribs, sint_mask, uint_mask);
    const std::string vs_src = inject_vk_locations_in_vs(var.vs_hlsl);
    std::vector<uint32_t> vs_spv;
    const std::string label = "prog_" + std::to_string(prog.id) + "_s" + std::to_string(sint_mask) + "_u" + std::to_string(uint_mask) + "_vs.hlsl";
    if (!compile_hlsl_to_spirv(vs_src, shaderc_vertex_shader, "main", label, vs_spv)) {
        prog.vs_variants[mkey] = VK_NULL_HANDLE;
        return VK_NULL_HANDLE;
    }
    VkShaderModule mod = create_shader_module(vs_spv);
    prog.vs_variants[mkey] = mod;
    return mod;
}

VkPipeline get_or_create_pipeline(VulkanProgram& prog,
                                  const VulkanRenderState& state,
                                  VkPrimitiveTopology topology,
                                  VkFormat color_fmt,
                                  VkFormat depth_fmt,
                                  const NativeVertexInputDesc& vi_desc,
                                  uint32_t sint_mask,
                                  uint32_t uint_mask,
                                  uint64_t state_seq_hint) {
    uint64_t shash = 0;
    if (state_seq_hint != UINT64_MAX && state_seq_hint == g_vk.cached_state_seq) {
        shash = g_vk.cached_state_hash;
    } else {
        shash = hash_render_state(state);
        if (state_seq_hint != UINT64_MAX) {
            g_vk.cached_state_seq = state_seq_hint;
            g_vk.cached_state_hash = shash;
        }
    }

    PipelineKey key{};
    key.prog_id = prog.id;
    key.topology = static_cast<uint32_t>(topology);
    key.color_format = static_cast<uint32_t>(color_fmt);
    key.depth_format = static_cast<uint32_t>(depth_fmt);
    key.sint_mask = sint_mask;
    key.uint_mask = uint_mask;
    key.vertex_layout_hash = vi_desc.layout_hash;
    key.state_hash = shash;

    if (g_vk.last_pipe_valid && key == g_vk.last_pipe_key) {
        return g_vk.last_pipe;
    }

    auto it = g_vk.pipelines.find(key);
    if (it != g_vk.pipelines.end()) {
        g_vk.last_pipe_valid = true;
        g_vk.last_pipe_key = key;
        g_vk.last_pipe = it->second;
        return it->second;
    }

    VkShaderModule vs_mod = get_or_compile_vs_variant(prog, sint_mask, uint_mask);
    if (!vs_mod) return VK_NULL_HANDLE;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs_mod;
    stages[0].pName = "main";

    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = prog.ps_module;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = vi_desc.binding_count;
    vi.pVertexBindingDescriptions = vi_desc.binding_count ? vi_desc.bindings : nullptr;
    vi.vertexAttributeDescriptionCount = vi_desc.attr_count;
    vi.pVertexAttributeDescriptions = vi_desc.attr_count ? vi_desc.attrs : nullptr;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = topology;
    ia.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1.0f;
    if (!state.cull_enabled) {
        rs.cullMode = VK_CULL_MODE_NONE;
    } else if (state.cull_mode == 0x0404) { // GL_FRONT
        rs.cullMode = VK_CULL_MODE_FRONT_BIT;
    } else if (state.cull_mode == 0x0408) { // GL_FRONT_AND_BACK
        rs.cullMode = VK_CULL_MODE_FRONT_AND_BACK;
    } else {
        rs.cullMode = VK_CULL_MODE_BACK_BIT;
    }
    // With Vulkan's negative viewport height (mapping clip Y=+1 to framebuffer top, matching D3D12/GL),
    // framebuffer Y-down winding is flipped relative to GL's Y-up framebuffer, so GL_CCW == VK_FRONT_FACE_CLOCKWISE.
    rs.frontFace = (state.front_face == 0x0900) ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.depthBiasEnable = state.polygon_offset_fill ? VK_TRUE : VK_FALSE;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = (depth_fmt != VK_FORMAT_UNDEFINED && state.depth_test) ? VK_TRUE : VK_FALSE;
    ds.depthWriteEnable = (depth_fmt != VK_FORMAT_UNDEFINED && state.depth_test && state.depth_write) ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp = gl_to_vk_compare_op(state.depth_func);
    ds.stencilTestEnable = (depth_fmt != VK_FORMAT_UNDEFINED && state.stencil_enable) ? VK_TRUE : VK_FALSE;
    ds.front.failOp = gl_to_vk_stencil_op(state.stencil_sfail);
    ds.front.depthFailOp = gl_to_vk_stencil_op(state.stencil_zfail);
    ds.front.passOp = gl_to_vk_stencil_op(state.stencil_zpass);
    ds.front.compareOp = gl_to_vk_compare_op(state.stencil_func);
    ds.front.compareMask = state.stencil_read_mask;
    ds.front.writeMask = state.stencil_write_mask;
    ds.front.reference = state.stencil_ref;
    ds.back = ds.front;

    VkPipelineColorBlendAttachmentState cb_att{};
    cb_att.blendEnable = state.blend_enabled ? VK_TRUE : VK_FALSE;
    cb_att.srcColorBlendFactor = gl_to_vk_blend_factor(state.blend_src_rgb);
    cb_att.dstColorBlendFactor = gl_to_vk_blend_factor(state.blend_dst_rgb);
    cb_att.colorBlendOp = gl_to_vk_blend_op(state.blend_eq_rgb);
    cb_att.srcAlphaBlendFactor = gl_to_vk_blend_factor(state.blend_src_alpha);
    cb_att.dstAlphaBlendFactor = gl_to_vk_blend_factor(state.blend_dst_alpha);
    cb_att.alphaBlendOp = gl_to_vk_blend_op(state.blend_eq_alpha);
    cb_att.colorWriteMask = state.color_mask & 0xF;

    const bool has_color = (color_fmt != VK_FORMAT_UNDEFINED);
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = has_color ? 1u : 0u;
    cb.pAttachments = has_color ? &cb_att : nullptr;

    const VkDynamicState dyn_states[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_DEPTH_BIAS,
    };
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 4;
    dyn.pDynamicStates = dyn_states;

    VkPipelineRenderingCreateInfo rend_ci{};
    rend_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rend_ci.colorAttachmentCount = has_color ? 1u : 0u;
    rend_ci.pColorAttachmentFormats = has_color ? &color_fmt : nullptr;
    rend_ci.depthAttachmentFormat = depth_fmt;
    rend_ci.stencilAttachmentFormat = (depth_fmt == VK_FORMAT_D24_UNORM_S8_UINT || depth_fmt == VK_FORMAT_D32_SFLOAT_S8_UINT)
        ? depth_fmt : VK_FORMAT_UNDEFINED;

    VkGraphicsPipelineCreateInfo gp_ci{};
    gp_ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_ci.pNext = &rend_ci;
    gp_ci.stageCount = 2;
    gp_ci.pStages = stages;
    gp_ci.pVertexInputState = &vi;
    gp_ci.pInputAssemblyState = &ia;
    gp_ci.pViewportState = &vp;
    gp_ci.pRasterizationState = &rs;
    gp_ci.pMultisampleState = &ms;
    gp_ci.pDepthStencilState = &ds;
    gp_ci.pColorBlendState = &cb;
    gp_ci.pDynamicState = &dyn;
    gp_ci.layout = g_vk.pipeline_layout;
    gp_ci.renderPass = VK_NULL_HANDLE;

    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.device, g_vk.pipeline_cache, 1, &gp_ci, nullptr, &pipeline) != VK_SUCCESS) {
        std::cerr << "[Vulkan] vkCreateGraphicsPipelines failed for prog " << prog.id << "\n";
        return VK_NULL_HANDLE;
    }

    g_vk.pipelines[key] = pipeline;
    g_vk.last_pipe_valid = true;
    g_vk.last_pipe_key = key;
    g_vk.last_pipe = pipeline;
    return pipeline;
}

VkPipeline create_postprocess_pipeline(const char* vs_hlsl,
                                       const char* ps_hlsl,
                                       const char* label,
                                       VkFormat color_format,
                                       VkPrimitiveTopology topology,
                                       bool alpha_blend,
                                       const VkVertexInputBindingDescription* vi_bindings,
                                       uint32_t vi_binding_count,
                                       const VkVertexInputAttributeDescription* vi_attrs,
                                       uint32_t vi_attr_count) {
    if (!g_vk.device || !vs_hlsl || !ps_hlsl) return VK_NULL_HANDLE;

    std::vector<uint32_t> vs_spv, ps_spv;
    if (!compile_hlsl_to_spirv(vs_hlsl, shaderc_vertex_shader, "main", std::string(label) + "_vs", vs_spv) ||
        !compile_hlsl_to_spirv(ps_hlsl, shaderc_fragment_shader, "main", std::string(label) + "_ps", ps_spv)) {
        return VK_NULL_HANDLE;
    }

    VkShaderModule vs_mod = create_shader_module(vs_spv);
    VkShaderModule ps_mod = create_shader_module(ps_spv);
    if (!vs_mod || !ps_mod) {
        if (vs_mod) vkDestroyShaderModule(g_vk.device, vs_mod, nullptr);
        if (ps_mod) vkDestroyShaderModule(g_vk.device, ps_mod, nullptr);
        return VK_NULL_HANDLE;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs_mod;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = ps_mod;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = vi_binding_count;
    vi.pVertexBindingDescriptions = vi_bindings;
    vi.vertexAttributeDescriptionCount = vi_attr_count;
    vi.pVertexAttributeDescriptions = vi_attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = topology;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = VK_FALSE;
    ds.depthWriteEnable = VK_FALSE;
    ds.stencilTestEnable = VK_FALSE;

    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (alpha_blend) {
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
    }

    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    static constexpr VkDynamicState kDynStates[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = kDynStates;

    VkPipelineRenderingCreateInfo rend_ci{};
    rend_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rend_ci.colorAttachmentCount = 1;
    rend_ci.pColorAttachmentFormats = &color_format;
    rend_ci.depthAttachmentFormat = VK_FORMAT_UNDEFINED;
    rend_ci.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;

    VkGraphicsPipelineCreateInfo gp_ci{};
    gp_ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_ci.pNext = &rend_ci;
    gp_ci.stageCount = 2;
    gp_ci.pStages = stages;
    gp_ci.pVertexInputState = &vi;
    gp_ci.pInputAssemblyState = &ia;
    gp_ci.pViewportState = &vp;
    gp_ci.pRasterizationState = &rs;
    gp_ci.pMultisampleState = &ms;
    gp_ci.pDepthStencilState = &ds;
    gp_ci.pColorBlendState = &cb;
    gp_ci.pDynamicState = &dyn;
    gp_ci.layout = g_vk.pipeline_layout;
    gp_ci.renderPass = VK_NULL_HANDLE;

    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.device, g_vk.pipeline_cache, 1, &gp_ci, nullptr, &pipeline) != VK_SUCCESS) {
        std::cerr << "[Vulkan] vkCreateGraphicsPipelines failed for post-process " << label << "\n";
        pipeline = VK_NULL_HANDLE;
    }

    vkDestroyShaderModule(g_vk.device, vs_mod, nullptr);
    vkDestroyShaderModule(g_vk.device, ps_mod, nullptr);
    return pipeline;
}

void destroy_all_pipelines() {
    if (!g_vk.device) return;
    auto destroy_pipe = [](VkPipeline& p) {
        if (p) { vkDestroyPipeline(g_vk.device, p, nullptr); p = VK_NULL_HANDLE; }
    };
    destroy_pipe(g_vk.pp_ps2_radiosity_pipe);
    destroy_pipe(g_vk.pp_ps2_composite_pipe);
    destroy_pipe(g_vk.pp_menu_blur_down_pipe);
    destroy_pipe(g_vk.pp_menu_blur_up_pipe);
    destroy_pipe(g_vk.pp_rain_droplet_pipe);
    destroy_pipe(g_vk.pp_video_pipe);
    g_vk.pp_pipe_format = VK_FORMAT_UNDEFINED;
    if (g_vk.pp_linear_clamp_sampler) {
        vkDestroySampler(g_vk.device, g_vk.pp_linear_clamp_sampler, nullptr);
        g_vk.pp_linear_clamp_sampler = VK_NULL_HANDLE;
    }
    for (auto& [k, pipe] : g_vk.pipelines) {
        if (pipe) vkDestroyPipeline(g_vk.device, pipe, nullptr);
    }
    g_vk.pipelines.clear();
    g_vk.last_pipe_valid = false;
    g_vk.last_pipe = VK_NULL_HANDLE;
    for (auto& [id, prog] : g_vk.programs) {
        if (prog.vs_module) vkDestroyShaderModule(g_vk.device, prog.vs_module, nullptr);
        if (prog.ps_module) vkDestroyShaderModule(g_vk.device, prog.ps_module, nullptr);
        for (auto& [mk, sm] : prog.vs_variants) {
            if (sm) vkDestroyShaderModule(g_vk.device, sm, nullptr);
        }
    }
    g_vk.programs.clear();
    g_vk.prog_ptrs.clear();
}

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
