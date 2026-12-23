#if defined(LCS_ENABLE_VULKAN)

// HLSL -> SPIR-V with the vendored glslang, and the two caches on disk: the compiled SPIR-V and the
// driver's pipeline cache. Both live next to the Direct3D 12 one, in build/shaders/.

#include "vulkan_internal.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>
#include <glslang/MachineIndependent/localintermediate.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

namespace lcs::graphics::vulkan {

namespace {

namespace fs = std::filesystem;

constexpr char kSpirvCachePath[] = "build/shaders/spirv_cache.bin";
constexpr char kPipelineCachePath[] = "build/shaders/vk_pipeline_cache.bin";
// Change the last digits whenever the compiler or its options change: old entries are then ignored.
constexpr uint64_t kSpirvCacheMagic = 0x31305650534C434CULL;    // "LCLSPV01"
constexpr uint64_t kPipelineCacheMagic = 0x31304350564C434CULL; // "LCLVPC01"
constexpr uint32_t kSpirvMagicNumber = 0x07230203;

uint64_t fnv1a(const void* data, size_t size, uint64_t h = 14695981039346656037ULL) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

struct SpirvKey {
    uint64_t a = 0;
    uint64_t b = 0;
    bool operator==(const SpirvKey&) const = default;
};
struct SpirvKeyHash {
    size_t operator()(const SpirvKey& k) const noexcept { return static_cast<size_t>(k.a ^ (k.b * 31)); }
};

// The file: the magic, then records of {key, size, checksum, words}. A record cut short by a crash or
// damaged ends the reading; the file is then rewritten with the good ones.
class SpirvCache {
public:
    void open() {
        if (m_opened) return;
        m_opened = true;
        const char* env = std::getenv("LCS_SHADER_CACHE");
        m_enabled = !(env && env[0] == '0');
        if (!m_enabled) return;

        std::error_code ec;
        fs::create_directories(fs::path(kSpirvCachePath).parent_path(), ec);
        std::ifstream in(kSpirvCachePath, std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();

        size_t at = 0;
        uint64_t magic = 0;
        bool intact = read(bytes, at, magic) && magic == kSpirvCacheMagic;
        while (intact && at < bytes.size()) {
            SpirvKey key;
            uint32_t words = 0;
            uint64_t check = 0;
            intact = read(bytes, at, key.a) && read(bytes, at, key.b) && read(bytes, at, words) && read(bytes, at, check);
            if (!intact || words == 0 || words > (bytes.size() - at) / 4) { intact = false; break; }
            std::vector<uint32_t> spirv(words);
            std::memcpy(spirv.data(), bytes.data() + at, words * size_t{4});
            at += words * size_t{4};
            if (fnv1a(spirv.data(), words * size_t{4}) != check || spirv[0] != kSpirvMagicNumber) { intact = false; break; }
            m_entries.emplace(key, std::move(spirv));
        }
        if (!intact) {
            m_out.open(kSpirvCachePath, std::ios::binary | std::ios::trunc);
            m_out.write(reinterpret_cast<const char*>(&kSpirvCacheMagic), sizeof(kSpirvCacheMagic));
            for (const auto& [key, spirv] : m_entries) write_record(key, spirv);
            m_out.flush();
        } else {
            m_out.open(kSpirvCachePath, std::ios::binary | std::ios::app);
        }
        std::cout << "[Vulkan] SPIR-V cache: " << m_entries.size() << " shaders.\n";
    }

    const std::vector<uint32_t>* find(const SpirvKey& key) const {
        const auto it = m_entries.find(key);
        return it == m_entries.end() ? nullptr : &it->second;
    }

    void add(const SpirvKey& key, const std::vector<uint32_t>& spirv) {
        if (!m_enabled || !m_entries.emplace(key, spirv).second) return;
        write_record(key, spirv);
        m_out.flush();
    }

private:
    template <typename T>
    static bool read(const std::vector<char>& bytes, size_t& at, T& out) {
        if (bytes.size() - at < sizeof(T)) return false;
        std::memcpy(&out, bytes.data() + at, sizeof(T));
        at += sizeof(T);
        return true;
    }

    void write_record(const SpirvKey& key, const std::vector<uint32_t>& spirv) {
        if (!m_out) return;
        const auto words = static_cast<uint32_t>(spirv.size());
        const uint64_t check = fnv1a(spirv.data(), spirv.size() * 4);
        m_out.write(reinterpret_cast<const char*>(&key.a), sizeof(key.a));
        m_out.write(reinterpret_cast<const char*>(&key.b), sizeof(key.b));
        m_out.write(reinterpret_cast<const char*>(&words), sizeof(words));
        m_out.write(reinterpret_cast<const char*>(&check), sizeof(check));
        m_out.write(reinterpret_cast<const char*>(spirv.data()), static_cast<std::streamsize>(spirv.size() * 4));
    }

    bool m_opened = false;
    bool m_enabled = false;
    std::unordered_map<SpirvKey, std::vector<uint32_t>, SpirvKeyHash> m_entries;
    std::ofstream m_out;
};

SpirvCache g_spirv_cache;
std::mutex g_compile_mutex;

bool compile_uncached(const std::string& source, VkShaderStageFlagBits stage, const std::string& label,
                      std::vector<uint32_t>& out_spirv) {
    static const bool s_glslang_ready = glslang::InitializeProcess();
    if (!s_glslang_ready) return false;

    const EShLanguage language = stage == VK_SHADER_STAGE_VERTEX_BIT ? EShLangVertex : EShLangFragment;
    const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules | EShMsgReadHlsl |
                                                   EShMsgHlslOffsets | EShMsgHlslLegalization);

    const char* text = source.data();
    const int length = static_cast<int>(source.size());
    const char* name = label.c_str();
    glslang::TShader shader(language);
    shader.setStringsWithLengthsAndNames(&text, &length, &name, 1);
    shader.setEntryPoint("main");
    shader.setSourceEntryPoint("main");
    shader.setEnvInput(glslang::EShSourceHlsl, language, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_3);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_6);
    // Where create_shared_pipeline_layout() puts b#, t# and s#.
    shader.setShiftBinding(glslang::EResUbo, 0);
    shader.setShiftBinding(glslang::EResTexture, kTextureBindingBase);
    shader.setShiftBinding(glslang::EResSampler, kSamplerBindingBase);
    shader.setAutoMapBindings(true);
    shader.setAutoMapLocations(true);

    if (!shader.parse(GetDefaultResources(), 100, false, messages)) {
        std::cerr << "[Vulkan] shader " << label << " does not compile:\n" << shader.getInfoLog() << "\n";
        return false;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages) || !program.mapIO()) {
        std::cerr << "[Vulkan] shader " << label << " does not link:\n" << program.getInfoLog() << "\n";
        return false;
    }
    const glslang::TIntermediate* intermediate = program.getIntermediate(language);
    if (!intermediate) return false;
    if (intermediate->needsLegalization()) {
        // Textures or samplers passed around as values: valid only after SPIRV-Tools' optimizer, which
        // is not vendored. The shader has to name them directly.
        std::cerr << "[Vulkan] shader " << label << " passes textures as values.\n";
        return false;
    }

    glslang::SpvOptions options{};
    options.disableOptimizer = true;
    spv::SpvBuildLogger logger;
    std::vector<unsigned int> spirv;
    glslang::GlslangToSpv(*intermediate, spirv, &logger, &options);
    if (spirv.empty()) {
        std::cerr << "[Vulkan] no SPIR-V for " << label << ":\n" << logger.getAllMessages() << "\n";
        return false;
    }
    out_spirv.assign(spirv.begin(), spirv.end());

    // LCS_VK_DUMP_SPV=dir: every module compiled, for spirv-val
    if (const char* dir = std::getenv("LCS_VK_DUMP_SPV"); dir && *dir) {
        std::error_code ec;
        fs::create_directories(dir, ec);
        std::ofstream(fs::path(dir) / (label + ".spv"), std::ios::binary)
            .write(reinterpret_cast<const char*>(out_spirv.data()), static_cast<std::streamsize>(out_spirv.size() * 4));
        std::ofstream(fs::path(dir) / label, std::ios::binary) << source;
    }
    return true;
}

} // namespace

bool compile_hlsl_to_spirv(const std::string& source, VkShaderStageFlagBits stage, const std::string& label,
                           std::vector<uint32_t>& out_spirv) {
    std::lock_guard<std::mutex> lock(g_compile_mutex);
    g_spirv_cache.open();
    SpirvKey key;
    key.a = fnv1a(source.data(), source.size());
    key.b = fnv1a(source.data(), source.size(), 0x9E3779B97F4A7C15ULL ^ static_cast<uint64_t>(stage)) ^ source.size();
    if (const auto* cached = g_spirv_cache.find(key)) {
        out_spirv = *cached;
        return true;
    }
    if (!compile_uncached(source, stage, label, out_spirv)) return false;
    g_spirv_cache.add(key, out_spirv);
    return true;
}

void create_pipeline_cache() {
    std::vector<char> data;
    {
        std::ifstream in(kPipelineCachePath, std::ios::binary);
        uint64_t magic = 0, check = 0;
        if (in.read(reinterpret_cast<char*>(&magic), sizeof(magic)) && magic == kPipelineCacheMagic &&
            in.read(reinterpret_cast<char*>(&check), sizeof(check))) {
            data.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (fnv1a(data.data(), data.size()) != check) data.clear();
        }
    }
    // The driver checks its own header (vendor, device, driver build) and ignores a cache that is not its.
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    ci.initialDataSize = data.size();
    ci.pInitialData = data.empty() ? nullptr : data.data();
    if (vkCreatePipelineCache(g_vk.device, &ci, nullptr, &g_vk.pipeline_cache) != VK_SUCCESS) {
        ci.initialDataSize = 0;
        ci.pInitialData = nullptr;
        if (vkCreatePipelineCache(g_vk.device, &ci, nullptr, &g_vk.pipeline_cache) != VK_SUCCESS) {
            g_vk.pipeline_cache = VK_NULL_HANDLE; // only a cache: pipelines are created without it
        }
    }
    g_vk.pipeline_cache_dirty = false;
}

void save_pipeline_cache() {
    if (!g_vk.pipeline_cache) return;
    size_t size = 0;
    if (g_vk.pipeline_cache_dirty && !g_vk.device_lost &&
        vkGetPipelineCacheData(g_vk.device, g_vk.pipeline_cache, &size, nullptr) == VK_SUCCESS && size > 0) {
        std::vector<char> data(size);
        if (vkGetPipelineCacheData(g_vk.device, g_vk.pipeline_cache, &size, data.data()) == VK_SUCCESS) {
            const std::string temp = std::string(kPipelineCachePath) + ".tmp";
            const uint64_t check = fnv1a(data.data(), size);
            std::error_code ec;
            fs::create_directories(fs::path(kPipelineCachePath).parent_path(), ec);
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(&kPipelineCacheMagic), sizeof(kPipelineCacheMagic));
            out.write(reinterpret_cast<const char*>(&check), sizeof(check));
            out.write(data.data(), static_cast<std::streamsize>(size));
            out.close();
            if (out) fs::rename(temp, kPipelineCachePath, ec);
        }
    }
    g_vk.pipeline_cache_dirty = false; // written, or not worth trying again until there is something new
}

void save_and_destroy_pipeline_cache() {
    if (!g_vk.pipeline_cache) return;
    save_pipeline_cache();
    vkDestroyPipelineCache(g_vk.device, g_vk.pipeline_cache, nullptr);
    g_vk.pipeline_cache = VK_NULL_HANDLE;
}

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
