#if defined(LCS_ENABLE_VULKAN)

// The Vulkan device, the swapchain and the frame. Vulkan 1.3 with dynamic rendering, no render passes.

#include "vulkan_internal.h"
#include "ui/imgui_overlay.h"

#if !defined(LCS_PLATFORM_WINDOWS)
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>
#include <SDL3/SDL_vulkan.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>

namespace lcs::graphics::vulkan {

VulkanState g_vk;

namespace {

constexpr uint64_t kSecond = 1'000'000'000ULL; // Vulkan's timeouts are in nanoseconds

const char* env_or_null(const char* name) {
    const char* value = std::getenv(name);
    return (value && value[0]) ? value : nullptr;
}

const char* result_name(VkResult r) {
    switch (r) {
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "out of host memory";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "out of device memory";
        case VK_ERROR_INITIALIZATION_FAILED: return "initialization failed";
        case VK_ERROR_DEVICE_LOST: return "device lost";
        case VK_ERROR_LAYER_NOT_PRESENT: return "layer not present";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "extension not present";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "feature not present";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "incompatible driver";
        case VK_ERROR_SURFACE_LOST_KHR: return "surface lost";
        case VK_ERROR_OUT_OF_DATE_KHR: return "out of date";
        case VK_TIMEOUT: return "timeout";
        default: return "error";
    }
}

// The GPU stopped answering (driver crash or update, overclock, reset). Nothing can be drawn any more:
// say so and close the game the normal way, so that the settings are saved (main tells the player why).
void on_device_lost() {
    if (g_vk.device_lost) return;
    g_vk.device_lost = true;
    std::cerr << "[Vulkan] The GPU stopped responding (device lost). Closing the game.\n" << std::flush;
#if defined(LCS_PLATFORM_WINDOWS)
    if (g_vk.native_window) PostMessageA(static_cast<HWND>(g_vk.native_window), WM_CLOSE, 0, 0);
#else
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit);
#endif
}

VKAPI_ATTR VkBool32 VKAPI_CALL on_debug_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                VkDebugUtilsMessageTypeFlagsEXT,
                                                const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    // The game draws its shadow map with the shaders it draws the world with: they need their alpha test
    // there, and Vulkan drops the colour they also write.
    if (data && data->pMessageIdName && std::strstr(data->pMessageIdName, "ShaderOutputNotConsumed")) return VK_FALSE;
    const bool error = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0;
    const uint32_t seen = (error ? g_vk.validation_errors : g_vk.validation_warnings).fetch_add(1);
    if (seen < 40) {
        std::cerr << (error ? "[Vulkan][VALIDATION ERROR] " : "[Vulkan][validation warning] ")
                  << (data && data->pMessage ? data->pMessage : "?") << "\n" << std::flush;
    }
    return VK_FALSE;
}

VkDebugUtilsMessengerCreateInfoEXT debug_messenger_info() {
    VkDebugUtilsMessengerCreateInfoEXT ci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    ci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    ci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    ci.pfnUserCallback = on_debug_message;
    return ci;
}

bool has_extension(const std::vector<VkExtensionProperties>& list, const char* name) {
    return std::any_of(list.begin(), list.end(),
                       [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
}

std::vector<VkExtensionProperties> instance_extensions(const char* layer) {
    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(layer, &count, nullptr);
    std::vector<VkExtensionProperties> list(count);
    vkEnumerateInstanceExtensionProperties(layer, &count, list.data());
    list.resize(count);
    return list;
}

// LCS_VK_VALIDATION=1 turns on the validation layer of the Vulkan SDK, =2 also its synchronisation checks.
bool create_instance() {
    std::vector<const char*> extensions;
#if defined(LCS_PLATFORM_WINDOWS)
    if (!g_vk.offscreen_only) {
        const auto available = instance_extensions(nullptr);
        for (const char* name : {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME}) {
            if (!has_extension(available, name)) {
                std::cerr << "[Vulkan] The driver has no " << name << ".\n";
                return false;
            }
            extensions.push_back(name);
        }
    }
#else
    if (!g_vk.offscreen_only) {
        uint32_t count = 0;
        const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
        if (!names || count == 0) {
            std::cerr << "[Vulkan] SDL_Vulkan_GetInstanceExtensions failed: " << SDL_GetError() << "\n";
            return false;
        }
        extensions.assign(names, names + count);
    }
#endif

    constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";
    const char* validation_env = env_or_null("LCS_VK_VALIDATION");
    const int validation = validation_env ? std::atoi(validation_env) : 0;
    std::vector<const char*> layers;
    VkDebugUtilsMessengerCreateInfoEXT messenger = debug_messenger_info();
    const VkBool32 sync_value = VK_TRUE;
    const VkLayerSettingEXT sync_setting{kValidationLayer, "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &sync_value};
    VkLayerSettingsCreateInfoEXT layer_settings{VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT};
    const void* next = nullptr;
    bool with_messenger = false;
    if (validation > 0) {
        uint32_t count = 0;
        vkEnumerateInstanceLayerProperties(&count, nullptr);
        std::vector<VkLayerProperties> available(count);
        vkEnumerateInstanceLayerProperties(&count, available.data());
        const bool found = std::any_of(available.begin(), available.end(), [&](const VkLayerProperties& l) {
            return std::strcmp(l.layerName, kValidationLayer) == 0;
        });
        if (found) {
            layers.push_back(kValidationLayer);
            const auto layer_extensions = instance_extensions(kValidationLayer);
            if (has_extension(layer_extensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) ||
                has_extension(instance_extensions(nullptr), VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
                extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
                with_messenger = true;
                next = &messenger; // also covers vkCreateInstance and vkDestroyInstance
            }
            if (validation > 1 && has_extension(layer_extensions, VK_EXT_LAYER_SETTINGS_EXTENSION_NAME)) {
                extensions.push_back(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
                layer_settings.settingCount = 1;
                layer_settings.pSettings = &sync_setting;
                layer_settings.pNext = next;
                next = &layer_settings;
            }
            std::cout << "[Vulkan] Validation layer on" << (validation > 1 ? ", with synchronisation checks" : "") << ".\n";
        } else {
            std::cerr << "[Vulkan] LCS_VK_VALIDATION is set, but " << kValidationLayer << " is not installed.\n";
        }
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "GTA: Liberty City Stories";
    app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app.pEngineName = "gta-lcs-recomp";
    app.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pNext = next;
    ci.pApplicationInfo = &app;
    ci.enabledLayerCount = static_cast<uint32_t>(layers.size());
    ci.ppEnabledLayerNames = layers.data();
    ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();
    if (!vk_check(vkCreateInstance(&ci, nullptr, &g_vk.instance), "vkCreateInstance")) {
        g_vk.instance = VK_NULL_HANDLE;
        return false;
    }
    volkLoadInstance(g_vk.instance);
    if (with_messenger) {
        vk_check(vkCreateDebugUtilsMessengerEXT(g_vk.instance, &messenger, nullptr, &g_vk.debug_messenger),
                 "vkCreateDebugUtilsMessengerEXT");
    }
    return true;
}

bool create_surface() {
    if (g_vk.offscreen_only) return true;
#if defined(LCS_PLATFORM_WINDOWS)
    VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    ci.hinstance = GetModuleHandleA(nullptr);
    ci.hwnd = static_cast<HWND>(g_vk.native_window);
    return vk_check(vkCreateWin32SurfaceKHR(g_vk.instance, &ci, nullptr, &g_vk.surface), "vkCreateWin32SurfaceKHR");
#else
    if (SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(g_vk.native_window), g_vk.instance, nullptr, &g_vk.surface)) return true;
    std::cerr << "[Vulkan] SDL_Vulkan_CreateSurface failed: " << SDL_GetError() << "\n";
    return false;
#endif
}

struct GpuCandidate {
    VkPhysicalDevice device = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    uint32_t queue_family = 0;
    int score = -1;
};

int device_type_score(VkPhysicalDeviceType type) {
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return 1;
        default: return 0;
    }
}

// The best GPU that can run the game, or the one LCS_VK_DEVICE names (its number in the list or part of its name).
bool choose_gpu() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(g_vk.instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    if (count == 0 || vkEnumeratePhysicalDevices(g_vk.instance, &count, devices.data()) < VK_SUCCESS) {
        std::cerr << "[Vulkan] No GPU with a Vulkan driver.\n";
        return false;
    }
    const char* wanted = env_or_null("LCS_VK_DEVICE");
    GpuCandidate best;
    for (uint32_t i = 0; i < count; ++i) {
        GpuCandidate c;
        c.device = devices[i];
        vkGetPhysicalDeviceProperties(c.device, &c.props);
        const char* problem = nullptr;
        if (c.props.apiVersion < VK_API_VERSION_1_3) {
            problem = "its driver is older than Vulkan 1.3";
        } else {
            VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
            vkGetPhysicalDeviceFeatures2(c.device, &f2);
            if (!f13.dynamicRendering || !f13.synchronization2 || !f13.shaderDemoteToHelperInvocation) {
                problem = "a required Vulkan 1.3 feature is missing";
            }
        }
        uint32_t extension_count = 0;
        vkEnumerateDeviceExtensionProperties(c.device, nullptr, &extension_count, nullptr);
        std::vector<VkExtensionProperties> extensions(extension_count);
        vkEnumerateDeviceExtensionProperties(c.device, nullptr, &extension_count, extensions.data());
        if (!problem && !g_vk.offscreen_only && !has_extension(extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            problem = "it cannot present to a window";
        }
        if (!problem) {
            uint32_t families = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(c.device, &families, nullptr);
            std::vector<VkQueueFamilyProperties> props(families);
            vkGetPhysicalDeviceQueueFamilyProperties(c.device, &families, props.data());
            for (uint32_t q = 0; q < families && c.score < 0; ++q) {
                if (!(props[q].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
                VkBool32 presents = VK_TRUE;
                if (!g_vk.offscreen_only) vkGetPhysicalDeviceSurfaceSupportKHR(c.device, q, g_vk.surface, &presents);
                if (!presents) continue;
                c.queue_family = q;
                c.score = device_type_score(c.props.deviceType);
            }
            if (c.score < 0) problem = "it cannot draw to this window";
        }
        if (problem) {
            std::cout << "[Vulkan] GPU " << i << " (" << c.props.deviceName << ") not used: " << problem << ".\n";
            continue;
        }
        if (wanted && (std::to_string(i) == wanted || std::strstr(c.props.deviceName, wanted))) c.score += 100;
        if (c.score > best.score) best = c;
    }
    if (!best.device) {
        std::cerr << "[Vulkan] No GPU can run the game with Vulkan 1.3.\n";
        return false;
    }
    if (wanted && best.score < 100) std::cerr << "[Vulkan] LCS_VK_DEVICE=" << wanted << " matches no usable GPU.\n";
    g_vk.physical_device = best.device;
    g_vk.device_props = best.props;
    g_vk.graphics_queue_family = best.queue_family;
    return true;
}

bool create_device() {
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(g_vk.physical_device, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateDeviceExtensionProperties(g_vk.physical_device, nullptr, &count, available.data());

    std::vector<const char*> extensions;
    if (!g_vk.offscreen_only) extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    g_vk.has_memory_budget = has_extension(available, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    if (g_vk.has_memory_budget) extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);

    VkPhysicalDeviceFeatures supported{};
    vkGetPhysicalDeviceFeatures(g_vk.physical_device, &supported);
    g_vk.has_anisotropy = supported.samplerAnisotropy == VK_TRUE;
    g_vk.has_depth_bias_clamp = supported.depthBiasClamp == VK_TRUE;

            VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    f13.shaderDemoteToHelperInvocation = VK_TRUE; // SPIR-V 1.6 has no other `discard`
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    features.features.samplerAnisotropy = supported.samplerAnisotropy;
    features.features.depthBiasClamp = supported.depthBiasClamp;
    // Direct3D never lets a bad index read outside the vertex buffer; the game's data is trusted no more here.
    features.features.robustBufferAccess = VK_TRUE;

    // What the shaders of FSR 3.1 / 4.1 use, where the card has it (the list of AMD's sample): half floats, small
    // integers, subgroup sizes, the integer dot product, cooperative matrices, derivatives in compute shaders.
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR matrices{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
    {
        VkPhysicalDeviceVulkan11Features have11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
        VkPhysicalDeviceVulkan12Features have12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &have11};
        VkPhysicalDeviceVulkan13Features have13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &have12};
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &have13};
        const bool matrix_ext = has_extension(available, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
        const bool derivatives_ext = has_extension(available, VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
        void** tail = &have11.pNext;
        if (matrix_ext) {
            *tail = &matrices;
            tail = &matrices.pNext;
        }
        if (derivatives_ext) *tail = &derivatives;
        vkGetPhysicalDeviceFeatures2(g_vk.physical_device, &query);
        matrices.pNext = derivatives.pNext = nullptr;
        matrices.cooperativeMatrixRobustBufferAccess = VK_FALSE;

        f11.storageBuffer16BitAccess = have11.storageBuffer16BitAccess;
        f11.uniformAndStorageBuffer16BitAccess = have11.uniformAndStorageBuffer16BitAccess;
        f12.descriptorBindingPartiallyBound = have12.descriptorBindingPartiallyBound;
        f12.shaderFloat16 = have12.shaderFloat16;
        f12.shaderInt8 = have12.shaderInt8;
        f12.storageBuffer8BitAccess = have12.storageBuffer8BitAccess;
        f12.uniformAndStorageBuffer8BitAccess = have12.uniformAndStorageBuffer8BitAccess;
        f12.shaderSubgroupExtendedTypes = have12.shaderSubgroupExtendedTypes;
        f12.vulkanMemoryModel = have12.vulkanMemoryModel;
        f12.vulkanMemoryModelDeviceScope = have12.vulkanMemoryModelDeviceScope;
        f13.subgroupSizeControl = have13.subgroupSizeControl;
        f13.computeFullSubgroups = have13.computeFullSubgroups;
        f13.shaderIntegerDotProduct = have13.shaderIntegerDotProduct;
        f13.maintenance4 = have13.maintenance4;
        features.features.shaderInt16 = supported.shaderInt16;
        features.features.shaderStorageImageWriteWithoutFormat = supported.shaderStorageImageWriteWithoutFormat;
        features.features.shaderStorageImageReadWithoutFormat = supported.shaderStorageImageReadWithoutFormat;
        if (matrix_ext && matrices.cooperativeMatrix) {
            matrices.pNext = f13.pNext;
            f13.pNext = &matrices;
            extensions.push_back(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
        }
        if (derivatives_ext) {
            derivatives.pNext = f13.pNext;
            f13.pNext = &derivatives;
            extensions.push_back(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
        }
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = g_vk.graphics_queue_family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;

    VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features};
    ci.queueCreateInfoCount = 1;
    ci.pQueueCreateInfos = &queue;
    ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();
    if (!vk_check(vkCreateDevice(g_vk.physical_device, &ci, nullptr, &g_vk.device), "vkCreateDevice")) {
        g_vk.device = VK_NULL_HANDLE;
        return false;
    }
    volkLoadDevice(g_vk.device);
    vkGetDeviceQueue(g_vk.device, g_vk.graphics_queue_family, 0, &g_vk.graphics_queue);
    set_upscaler_backend();
    return true;
}

bool create_frame_contexts() {
    for (FrameContext& f : g_vk.frames) {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.queueFamilyIndex = g_vk.graphics_queue_family;
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        if (!vk_check(vkCreateCommandPool(g_vk.device, &pool, nullptr, &f.cmd_pool), "vkCreateCommandPool")) return false;

        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = f.cmd_pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 2;
        VkCommandBuffer buffers[2]{};
        if (!vk_check(vkAllocateCommandBuffers(g_vk.device, &ai, buffers), "vkAllocateCommandBuffers")) return false;
        f.cmd = buffers[0];
        f.upload_cmd = buffers[1];

        const VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (!vk_check(vkCreateSemaphore(g_vk.device, &sem, nullptr, &f.image_available), "vkCreateSemaphore")) return false;
        const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
        if (!vk_check(vkCreateFence(g_vk.device, &fence, nullptr, &f.in_flight), "vkCreateFence")) return false;
    }
    return true;
}

void destroy_frame_contexts() {
    for (FrameContext& f : g_vk.frames) {
        if (g_vk.allocator) destroy_upload_chunks(f);
        for (const VkDescriptorPool pool : f.desc_pools) vkDestroyDescriptorPool(g_vk.device, pool, nullptr);
        if (f.in_flight) vkDestroyFence(g_vk.device, f.in_flight, nullptr);
        if (f.image_available) vkDestroySemaphore(g_vk.device, f.image_available, nullptr);
        if (f.cmd_pool) vkDestroyCommandPool(g_vk.device, f.cmd_pool, nullptr);
        f = FrameContext{};
    }
}

void destroy_swapchain_images() {
    for (const VkImageView view : g_vk.swapchain_views) vkDestroyImageView(g_vk.device, view, nullptr);
    for (const VkSemaphore sem : g_vk.render_finished) vkDestroySemaphore(g_vk.device, sem, nullptr);
    g_vk.swapchain_views.clear();
    g_vk.render_finished.clear();
    g_vk.swapchain_images.clear();
    g_vk.swapchain_layouts.clear();
}

void destroy_swapchain() {
    destroy_swapchain_images();
    if (g_vk.swapchain) vkDestroySwapchainKHR(g_vk.device, g_vk.swapchain, nullptr);
    g_vk.swapchain = VK_NULL_HANDLE;
}

// The size the swapchain must have now; 0x0 while the window is minimised or the surface cannot be asked.
VkExtent2D surface_extent(VkSurfaceCapabilitiesKHR* out_caps = nullptr) {
    VkSurfaceCapabilitiesKHR caps{};
    if (g_vk.offscreen_only || !g_vk.surface ||
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.physical_device, g_vk.surface, &caps) != VK_SUCCESS) {
        return {0, 0};
    }
    if (out_caps) *out_caps = caps;
    if (caps.currentExtent.width != UINT32_MAX) return caps.currentExtent;
    // Wayland: the window takes the size of what is presented.
    return {std::clamp(g_vk.requested_extent.width, caps.minImageExtent.width, caps.maxImageExtent.width),
            std::clamp(g_vk.requested_extent.height, caps.minImageExtent.height, caps.maxImageExtent.height)};
}

VkSurfaceFormatKHR choose_surface_format() {
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physical_device, g_vk.surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physical_device, g_vk.surface, &count, formats.data());
    formats.resize(count);
    // The game writes finished sRGB values: an *_SRGB format would convert them again.
    for (const VkFormat wanted : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}) {
        for (const VkSurfaceFormatKHR& f : formats) {
            if (f.format == wanted && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return f;
        }
    }
    return {VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
}

VkPresentModeKHR choose_present_mode(uint32_t sync_interval) {
    if (sync_interval != 0) return VK_PRESENT_MODE_FIFO_KHR; // always there
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physical_device, g_vk.surface, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physical_device, g_vk.surface, &count, modes.data());
    modes.resize(count);
    for (const VkPresentModeKHR wanted : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR}) {
        if (std::find(modes.begin(), modes.end(), wanted) != modes.end()) return wanted;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

// Replaces the swapchain; the GPU must be idle. Without one (minimised window) frames are drawn and not shown.
bool create_swapchain() {
    VkSurfaceCapabilitiesKHR caps{};
    const VkExtent2D extent = surface_extent(&caps);
    if (extent.width == 0 || extent.height == 0) {
        destroy_swapchain();
        return false;
    }
    const VkSurfaceFormatKHR format = choose_surface_format();
    if (format.format == VK_FORMAT_UNDEFINED) {
        std::cerr << "[Vulkan] The window has no 8-bit colour format.\n";
        destroy_swapchain();
        return false;
    }

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = g_vk.surface;
    ci.minImageCount = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount > 0) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = format.format;
    ci.imageColorSpace = format.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    (caps.supportedUsageFlags & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        ci.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(
            caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1u)); // the lowest one offered
    }
    ci.presentMode = choose_present_mode(g_vk.current_sync_interval);
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = g_vk.swapchain;
    VkSwapchainKHR created = VK_NULL_HANDLE;
    const bool ok = vk_check(vkCreateSwapchainKHR(g_vk.device, &ci, nullptr, &created), "vkCreateSwapchainKHR");
    destroy_swapchain();
    if (!ok) return false;

    g_vk.swapchain = created;
    g_vk.swapchain_format = format.format;
    g_vk.swapchain_extent = extent;
    g_vk.swapchain_direct = (ci.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;

    uint32_t count = 0;
    vkGetSwapchainImagesKHR(g_vk.device, created, &count, nullptr);
    g_vk.swapchain_images.resize(count);
    if (!vk_check(vkGetSwapchainImagesKHR(g_vk.device, created, &count, g_vk.swapchain_images.data()), "vkGetSwapchainImagesKHR")) {
        destroy_swapchain();
        return false;
    }
    g_vk.swapchain_layouts.assign(count, VK_IMAGE_LAYOUT_UNDEFINED);
    for (const VkImage image : g_vk.swapchain_images) {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = format.format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        VkSemaphore sem = VK_NULL_HANDLE;
        const VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        const bool made = vk_check(vkCreateImageView(g_vk.device, &vci, nullptr, &view), "vkCreateImageView (swapchain)") &&
                          vk_check(vkCreateSemaphore(g_vk.device, &sci, nullptr, &sem), "vkCreateSemaphore");
        if (view) g_vk.swapchain_views.push_back(view);
        if (sem) g_vk.render_finished.push_back(sem);
        if (!made) {
            destroy_swapchain();
            return false;
        }
    }
    return true;
}

// The window, its size or the vsync mode changed.
void refresh_targets() {
    vkDeviceWaitIdle(g_vk.device);
    g_vk.targets_dirty = false;
    const bool resized = g_vk.main_extent.width != g_vk.requested_extent.width ||
                         g_vk.main_extent.height != g_vk.requested_extent.height;
    g_vk.main_extent = g_vk.requested_extent;
    if (!g_vk.offscreen_only) create_swapchain();
    if (resized || !g_vk.main_depth.image) {
        create_main_depth(g_vk.main_extent.width, g_vk.main_extent.height);
        retire_texture_image(g_vk.main_color);
    }
    if (g_vk.viewport.width <= 0.0f) { // the first time; a resize already set the bridge's letterboxed viewport
        g_vk.viewport = {0.0f, 0.0f, static_cast<float>(g_vk.main_extent.width),
                         static_cast<float>(g_vk.main_extent.height), 0.0f, 1.0f};
        g_vk.scissor = {{0, 0}, g_vk.main_extent};
    }
}

// An image of the window for this frame. Without one the frame is still drawn, off screen.
bool acquire_image(FrameContext& f) {
    if (g_vk.offscreen_only) return false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!g_vk.swapchain) {
            const VkExtent2D extent = surface_extent();
            if (extent.width == 0 || extent.height == 0) return false;
            g_vk.targets_dirty = true;
        }
        if (g_vk.targets_dirty) refresh_targets();
        if (!g_vk.swapchain) return false;
        const VkResult result = vkAcquireNextImageKHR(g_vk.device, g_vk.swapchain, kSecond, f.image_available,
                                                      VK_NULL_HANDLE, &g_vk.current_image_index);
        switch (result) {
            case VK_SUBOPTIMAL_KHR: {
                const VkExtent2D now = surface_extent();
                if (now.width != g_vk.swapchain_extent.width || now.height != g_vk.swapchain_extent.height) {
                    g_vk.targets_dirty = true; // for the next frame: this image is ours already
                }
                return true;
            }
            case VK_SUCCESS:
                return true;
            case VK_ERROR_SURFACE_LOST_KHR:
                vkDeviceWaitIdle(g_vk.device);
                destroy_swapchain();
                vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, nullptr);
                g_vk.surface = VK_NULL_HANDLE;
                if (!create_surface()) return false;
                g_vk.targets_dirty = true;
                break;
            case VK_ERROR_OUT_OF_DATE_KHR:
                g_vk.targets_dirty = true;
                break;
            case VK_TIMEOUT:
            case VK_NOT_READY:
                return false;
            default:
                vk_check(result, "vkAcquireNextImageKHR");
                return false;
        }
    }
    return false;
}

bool wait_for_frame(const FrameContext& f) {
    for (int seconds = 0; seconds < 20; seconds += 5) {
        const VkResult result = vkWaitForFences(g_vk.device, 1, &f.in_flight, VK_TRUE, 5 * kSecond);
        if (result == VK_SUCCESS) return true;
        if (result != VK_TIMEOUT) {
            vk_check(result, "vkWaitForFences");
            return false;
        }
        std::cerr << "[Vulkan] Still waiting for the GPU to finish a frame.\n" << std::flush;
    }
    on_device_lost();
    return false;
}

void upload_white_pixel() {
    if (g_vk.white_tex.layout != VK_IMAGE_LAYOUT_UNDEFINED) return;
    const VkCommandBuffer cmd = frame_upload_cmd();
    transition_texture(cmd, g_vk.white_tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue white{{1.0f, 1.0f, 1.0f, 1.0f}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, g_vk.white_tex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &range);
    transition_texture(cmd, g_vk.white_tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

// The commands recorded so far no longer say what is bound.
void forget_bound_state() {
    g_vk.bound_pipeline = VK_NULL_HANDLE;
    g_vk.bound_ebo = VK_NULL_HANDLE;
    g_vk.bound_vb_count = 0;
    g_vk.viewport_dirty = true;
    g_vk.scissor_dirty = true;
    g_vk.bound_stencil_ref = UINT32_MAX;
    g_vk.bound_depth_bias_valid = false;
}

// A texture attached to the bound frame buffer, when it can be drawn to.
VulkanTexture* fbo_attachment(uint32_t tex_id, bool depth) {
    if (tex_id == 0) return nullptr;
    VulkanTexture* tex = get_or_ready_texture(tex_id);
    return (tex != &g_vk.white_tex && tex->view && tex->is_depth == depth) ? tex : nullptr;
}

bool format_has_stencil(VkFormat format) {
    return format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

void write_bmp(const std::string& path, const ReadbackJob& job) {
    const uint32_t stride = (job.width * 3 + 3) & ~3u;
    std::vector<uint8_t> bmp(54 + static_cast<size_t>(stride) * job.height, 0);
    auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&bmp[at], &v, 4); };
    bmp[0] = 'B';
    bmp[1] = 'M';
    put32(2, static_cast<uint32_t>(bmp.size()));
    put32(10, 54);
    put32(14, 40);
    put32(18, job.width);
    put32(22, job.height);
    bmp[26] = 1;
    bmp[28] = 24;
    put32(34, stride * job.height);
    const int red = job.bgra ? 2 : 0;
    for (uint32_t y = 0; y < job.height; ++y) {
        const uint8_t* src = job.mapped + static_cast<size_t>(job.height - 1 - y) * job.width * 4;
        uint8_t* dst = &bmp[54 + static_cast<size_t>(y) * stride];
        for (uint32_t x = 0; x < job.width; ++x) {
            dst[x * 3 + 0] = src[x * 4 + 2 - red];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4 + red];
        }
    }
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
    if (!out) std::cerr << "[Vulkan] Could not write the screenshot " << path << ".\n";
}

// Averages the pixels under each output pixel, like the Direct3D 12 backend's thumbnails.
std::vector<uint8_t> box_downscale(const ReadbackJob& job, const gfx::PixelRect& src, uint32_t ow, uint32_t oh) {
    const uint32_t sx = static_cast<uint32_t>(src.x), sy = static_cast<uint32_t>(src.y);
    const uint32_t sw = static_cast<uint32_t>(src.w), sh = static_cast<uint32_t>(src.h);
    std::vector<uint8_t> out(static_cast<size_t>(ow) * oh * 4);
    const int red = job.bgra ? 2 : 0;
    for (uint32_t y = 0; y < oh; ++y) {
        const uint32_t y0 = y * sh / oh, y1 = std::max(y0 + 1, (y + 1) * sh / oh);
        for (uint32_t x = 0; x < ow; ++x) {
            const uint32_t x0 = x * sw / ow, x1 = std::max(x0 + 1, (x + 1) * sw / ow);
            uint32_t sum[3] = {};
            for (uint32_t yy = y0; yy < y1; ++yy) {
                const uint8_t* row = job.mapped + (static_cast<size_t>(sy + yy) * job.width + sx) * 4;
                for (uint32_t xx = x0; xx < x1; ++xx) {
                    sum[0] += row[xx * 4 + red];
                    sum[1] += row[xx * 4 + 1];
                    sum[2] += row[xx * 4 + 2 - red];
                }
            }
            const uint32_t n = (y1 - y0) * (x1 - x0);
            uint8_t* d = &out[(static_cast<size_t>(y) * ow + x) * 4];
            for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>(sum[c] / n);
            d[3] = 255;
        }
    }
    return out;
}

void take_screenshot() {
    if (g_vk.screenshot_path.empty()) return;
    const std::string path = std::move(g_vk.screenshot_path);
    g_vk.screenshot_path.clear();
    const MainTarget main = main_target();
    record_readback(main.image, *main.layout, g_vk.swapchain_format, g_vk.main_extent.width, g_vk.main_extent.height,
                    [path](const ReadbackJob& job) { write_bmp(path, job); });
}

// Leaves the finished frame in the swapchain's image, ready to present.
void finish_swapchain_image(VkCommandBuffer cmd) {
    const uint32_t i = g_vk.current_image_index;
    const VkImage image = g_vk.swapchain_images[i];
    VkImageLayout& layout = g_vk.swapchain_layouts[i];
    if (g_vk.use_main_color) {
        transition_texture(cmd, g_vk.main_color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition_image_layout(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        VkImageBlit region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffsets[1] = {static_cast<int32_t>(g_vk.main_extent.width), static_cast<int32_t>(g_vk.main_extent.height), 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstOffsets[1] = {static_cast<int32_t>(g_vk.swapchain_extent.width), static_cast<int32_t>(g_vk.swapchain_extent.height), 1};
        vkCmdBlitImage(cmd, g_vk.main_color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_LINEAR);
    }
    transition_image_layout(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
}

bool submit_frame(FrameContext& f) {
    VkCommandBufferSubmitInfo commands[2]{};
    uint32_t command_count = 0;
    auto add = [&](VkCommandBuffer cmd) {
        commands[command_count].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        commands[command_count++].commandBuffer = cmd;
    };
    if (f.upload_cmd_open) {
        // The buffers copied to video memory; each texture has its own barrier.
        VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(f.upload_cmd, &dep);
        f.upload_cmd_open = false;
        if (vk_check(vkEndCommandBuffer(f.upload_cmd), "vkEndCommandBuffer (uploads)")) add(f.upload_cmd);
    }
    if (vk_check(vkEndCommandBuffer(f.cmd), "vkEndCommandBuffer")) add(f.cmd);

    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = f.image_available;
    wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = command_count;
    si.pCommandBufferInfos = commands;
    if (g_vk.image_acquired) {
        signal.semaphore = g_vk.render_finished[g_vk.current_image_index];
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &wait;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &signal;
    }
    vkResetFences(g_vk.device, 1, &f.in_flight);
    if (vk_check(vkQueueSubmit2(g_vk.graphics_queue, 1, &si, f.in_flight), "vkQueueSubmit2")) return true;
    on_device_lost(); // the fence would never be signalled
    return false;
}

void present_image() {
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &g_vk.render_finished[g_vk.current_image_index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &g_vk.swapchain;
    pi.pImageIndices = &g_vk.current_image_index;
    const VkResult result = vkQueuePresentKHR(g_vk.graphics_queue, &pi);
    if (result == VK_SUCCESS) return;
    if (result == VK_SUBOPTIMAL_KHR) {
        const VkExtent2D now = surface_extent();
        if (now.width != g_vk.swapchain_extent.width || now.height != g_vk.swapchain_extent.height) g_vk.targets_dirty = true;
    } else if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR) {
        g_vk.targets_dirty = true;
    } else {
        vk_check(result, "vkQueuePresentKHR");
    }
}

bool init_all(void* native_window, uint32_t width, uint32_t height) {
    if (!vk_check(volkInitialize(), "finding the Vulkan loader")) return false;
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3) {
        std::cerr << "[Vulkan] The Vulkan loader is older than 1.3.\n";
        return false;
    }
    g_vk.native_window = native_window;
    g_vk.offscreen_only = native_window == nullptr;
#if !defined(LCS_PLATFORM_WINDOWS)
    // A hidden Wayland window never gives its images back.
    if (const char* hidden = env_or_null("LCS_HIDDEN_WINDOW"); hidden && hidden[0] == '1') g_vk.offscreen_only = true;
#endif
    g_vk.render_thread = std::this_thread::get_id();
    g_vk.requested_extent = {std::max(1u, width), std::max(1u, height)};

    if (!create_instance() || !create_surface() || !choose_gpu() || !create_device() || !create_allocator()) return false;
    create_pipeline_cache();
    if (!create_shared_pipeline_layout() || !create_postprocess_sampler() || !create_white_fallback_texture() ||
        !create_frame_contexts()) {
        return false;
    }
    refresh_targets();
    if (!g_vk.main_depth.image) return false;
    if (!g_vk.offscreen_only && !g_vk.swapchain) {
        const VkExtent2D extent = surface_extent();
        if (extent.width != 0 && extent.height != 0) return false; // not merely minimised
    }
    g_vk.initialized = true;

    if (!std::getenv("LCS_NO_IMGUI") && native_window) {
        lcs::ui_overlay::VulkanInit ui{};
        ui.instance = g_vk.instance;
        ui.physical_device = g_vk.physical_device;
        ui.device = g_vk.device;
        ui.queue = g_vk.graphics_queue;
        ui.queue_family = g_vk.graphics_queue_family;
        ui.color_format = static_cast<uint32_t>(g_vk.swapchain_format);
        ui.depth_format = static_cast<uint32_t>(g_vk.depth_format);
        ui.frames_in_flight = kFramesInFlight;
        if (!lcs::ui_overlay::init_vulkan(native_window, ui)) return false; // the game needs its menus
    }

    const uint32_t v = g_vk.device_props.apiVersion;
    std::cout << "[Vulkan] " << g_vk.device_props.deviceName << ", Vulkan " << VK_API_VERSION_MAJOR(v) << "."
              << VK_API_VERSION_MINOR(v) << "." << VK_API_VERSION_PATCH(v) << ", " << g_vk.main_extent.width << "x"
              << g_vk.main_extent.height << (g_vk.offscreen_only ? ", off screen" : "") << "\n";
    return true;
}

} // namespace

bool vk_check(VkResult result, const char* what) {
    if (result >= VK_SUCCESS) return true;
    std::cerr << "[Vulkan] " << what << " failed: " << result_name(result) << " (" << static_cast<int>(result) << ").\n" << std::flush;
    if (result == VK_ERROR_DEVICE_LOST) on_device_lost();
    return false;
}

void reset_descriptor_sets(FrameContext& f) {
    for (const VkDescriptorPool pool : f.desc_pools) vkResetDescriptorPool(g_vk.device, pool, 0);
    f.desc_pool_idx = 0;
    f.desc_cache.clear();
    f.last_desc_valid = false;
}

// b1 of every shader: the colour grading, and in w which textures use stochastic sampling (one copy per value).
void upload_color_grading(FrameContext& f) {
    const size_t stride = uniform_alignment();
    const VulkanUploadSlice slice = alloc_upload_slice(f, stride * std::size(f.color_grade_ubo_offsets), stride);
    if (!slice.cpu_ptr) return;
    f.color_grade_ubo_buffer = slice.buffer;
    for (uint32_t mask = 0; mask < std::size(f.color_grade_ubo_offsets); ++mask) {
        const float values[4] = {g_vk.color_grade[0], g_vk.color_grade[1], g_vk.color_grade[2], static_cast<float>(mask)};
        std::memcpy(slice.cpu_ptr + mask * stride, values, sizeof(values));
        f.color_grade_ubo_offsets[mask] = slice.offset + mask * stride;
    }
}

MainTarget main_target() {
    if (g_vk.use_main_color) return {g_vk.main_color.image, g_vk.main_color.view, &g_vk.main_color.layout};
    const uint32_t i = g_vk.current_image_index;
    return {g_vk.swapchain_images[i], g_vk.swapchain_views[i], &g_vk.swapchain_layouts[i]};
}

bool ensure_frame_open() {
    if (g_vk.frame_active) return true;
    begin_vulkan_frame();
    return g_vk.frame_active;
}

void ensure_rendering_begun() {
    if (!g_vk.frame_active || g_vk.rendering_active) return;
    const VkCommandBuffer cmd = g_vk.frames[g_vk.frame_idx].cmd;

    VkImageView color_view = VK_NULL_HANDLE;
    VulkanTexture* depth = nullptr;
    bool clear_color = false;
    g_vk.active = {};
    if (g_vk.bound_fbo == 0 && g_vk.scene_open) {
        transition_texture(cmd, g_vk.scene_color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        color_view = g_vk.scene_color.view;
        clear_color = !g_vk.scene_cleared;
        g_vk.scene_cleared = true;
        g_vk.active.color_format = g_vk.scene_color.format;
        g_vk.active.extent = {g_vk.scene_color.width, g_vk.scene_color.height};
        g_vk.active.samples = g_vk.scene.samples;
        g_vk.active.scale_x = static_cast<float>(g_vk.scene_color.width) / static_cast<float>(g_vk.main_extent.width);
        g_vk.active.scale_y = static_cast<float>(g_vk.scene_color.height) / static_cast<float>(g_vk.main_extent.height);
        if (g_vk.scene.upscaler) g_vk.active.jitter = scene_motion().jitter();
        depth = &g_vk.scene_depth;
    } else if (g_vk.bound_fbo == 0) {
        const MainTarget main = main_target();
        transition_image_layout(cmd, main.image, VK_IMAGE_ASPECT_COLOR_BIT, *main.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        *main.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color_view = main.view;
        clear_color = !g_vk.main_cleared;
        g_vk.main_cleared = true;
        g_vk.active.color_format = g_vk.swapchain_format;
        g_vk.active.extent = g_vk.main_extent;
        depth = &g_vk.main_depth;
    } else {
        VulkanTexture* color = fbo_attachment(g_vk.bound_fbo_color_tex, false);
        depth = fbo_attachment(g_vk.bound_fbo_depth_tex, true);
        if (!color && !depth) return;
        if (color) {
            clear_color = color->layout == VK_IMAGE_LAYOUT_UNDEFINED;
            transition_texture(cmd, *color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            color_view = color->view;
            g_vk.active.color_format = color->format;
        }
        const VulkanTexture& first = color ? *color : *depth;
        g_vk.active.extent = {first.width, first.height};
        if (color && depth) {
            g_vk.active.extent = {std::min(color->width, depth->width), std::min(color->height, depth->height)};
        }
    }

    VkRenderingAttachmentInfo color_info{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color_info.imageView = color_view;
    color_info.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_info.loadOp = clear_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    color_info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_info.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};

    VkRenderingAttachmentInfo depth_info{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    if (depth) {
        const bool stale = depth == &g_vk.main_depth && g_vk.main_depth_stale;
        if (stale) g_vk.main_depth_stale = false;
        depth_info.loadOp = (stale || depth->layout == VK_IMAGE_LAYOUT_UNDEFINED) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        transition_texture(cmd, *depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        depth_info.imageView = depth->view;
        depth_info.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth_info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth_info.clearValue.depthStencil = {1.0f, 0};
        g_vk.active.depth_format = depth->format;
    }

    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, g_vk.active.extent};
    ri.layerCount = 1;
    ri.colorAttachmentCount = color_view ? 1u : 0u;
    ri.pColorAttachments = color_view ? &color_info : nullptr;
    ri.pDepthAttachment = depth ? &depth_info : nullptr;
    ri.pStencilAttachment = (depth && format_has_stencil(depth->format)) ? &depth_info : nullptr;
    vkCmdBeginRendering(cmd, &ri);
    g_vk.rendering_active = true;
    forget_bound_state();
}

void paint_content_bars() {
    if (g_vk.video_overlay_active) return; // the video covers the window
    const auto bars = gfx::content_bars(g_vk.main_extent.width, g_vk.main_extent.height, g_vk.content);
    if (bars[0].w <= 0 && bars[1].w <= 0) return;
    ensure_rendering_begun();
    if (!g_vk.rendering_active || g_vk.active.scale_x != 1.0f || g_vk.active.scale_y != 1.0f || g_vk.bound_fbo != 0) return;
    VkClearAttachment black{};
    black.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    black.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    for (const gfx::PixelRect& r : bars) {
        if (r.w <= 0 || r.h <= 0) continue;
        const VkClearRect rect{{{r.x, r.y}, {static_cast<uint32_t>(r.w), static_cast<uint32_t>(r.h)}}, 0, 1};
        vkCmdClearAttachments(g_vk.frames[g_vk.frame_idx].cmd, 1, &black, 1, &rect);
    }
}

void end_rendering_if_active() {
    if (!g_vk.rendering_active) return;
    vkCmdEndRendering(g_vk.frames[g_vk.frame_idx].cmd);
    g_vk.rendering_active = false;
}

bool init_vulkan_device(void* native_window, uint32_t width, uint32_t height) {
    if (g_vk.initialized) return true;
    if (init_all(native_window, width, height)) return true;
    shutdown_vulkan(); // whatever was created: another backend can take the window
    return false;
}

void resize_vulkan_swapchain(uint32_t width, uint32_t height) {
    if (!g_vk.initialized || width == 0 || height == 0) return;
    if (width == g_vk.requested_extent.width && height == g_vk.requested_extent.height) return;
    g_vk.requested_extent = {width, height};
    g_vk.targets_dirty = true;
}

void wait_vulkan_frame_latency() {
    if (!g_vk.initialized || g_vk.device_lost || g_vk.frame_active) return;
    // Before the input is read: the frame to come then waits for nothing else.
    vkWaitForFences(g_vk.device, 1, &g_vk.frames[g_vk.frame_idx].in_flight, VK_TRUE, kSecond / 10);
}

void begin_vulkan_frame() {
    if (!g_vk.initialized || g_vk.frame_active || g_vk.device_lost) return;
    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    if (!wait_for_frame(f)) return;

    g_vk.image_acquired = acquire_image(f);
    if (g_vk.targets_dirty && !g_vk.image_acquired) refresh_targets(); // off screen or minimised: the new size
    if (g_vk.device_lost) return;
    if (!g_vk.main_depth.image) {
        on_device_lost(); // no memory for the depth buffer
        return;
    }
    if (!g_vk.image_acquired && !g_vk.offscreen_only) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5)); // nothing paces a minimised window
    }

    g_vk.use_main_color = !g_vk.image_acquired || !g_vk.swapchain_direct ||
                          g_vk.swapchain_extent.width != g_vk.main_extent.width ||
                          g_vk.swapchain_extent.height != g_vk.main_extent.height;
    if (g_vk.use_main_color && (!g_vk.main_color.image || g_vk.main_color.format != g_vk.swapchain_format)) {
        retire_texture_image(g_vk.main_color);
        if (!create_texture_image(g_vk.main_color, g_vk.main_extent.width, g_vk.main_extent.height, 1, g_vk.swapchain_format,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
            on_device_lost(); // no memory for the picture itself
            return;
        }
    }
    ensure_scene_targets();
    // The first pass clears it. (main_color keeps its layout: the previous frame may still be writing to it.)
    if (g_vk.image_acquired) g_vk.swapchain_layouts[g_vk.current_image_index] = VK_IMAGE_LAYOUT_UNDEFINED;

    vkResetCommandPool(g_vk.device, f.cmd_pool, 0);
    if (f.desc_cache.full()) reset_descriptor_sets(f);
    f.dyn_buf_cache.clear();
    f.last_desc_valid = false;
    f.upload_cmd_open = false;

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!vk_check(vkBeginCommandBuffer(f.cmd, &bi), "vkBeginCommandBuffer")) {
        on_device_lost(); // no memory left; the acquired image cannot be given back either
        return;
    }

    g_vk.frame_active = true;
    g_vk.rendering_active = false;
    g_vk.main_cleared = false;
    g_vk.scene_open = !g_vk.scene.direct() && (!g_vk.scene.upscaler || g_vk.scene_expected);
    if (g_vk.scene.upscaler) begin_upscaler_scene();
    g_vk.scene_cleared = false;
    g_vk.main_depth_stale = false;
    g_vk.rain_droplets_drawn_this_frame = false;
    g_vk.bound_fbo = 0;
    g_vk.bound_fbo_color_tex = 0;
    g_vk.bound_fbo_depth_tex = 0;
    forget_bound_state();

    service_readbacks(false);
    flush_deferred_destroys(g_vk.total_frames);
    begin_frame_uploads(f);
    upload_white_pixel();
    // Ten quiet seconds or so after the last new pipeline: a crash later on does not lose them.
    if (g_vk.pipeline_cache_dirty && g_vk.total_frames > g_vk.last_pipeline_frame + 600) save_pipeline_cache();
}

void clear_vulkan_targets(bool clear_color, const float color[4],
                          bool clear_depth, float depth,
                          bool clear_stencil, uint8_t stencil) {
    if ((!clear_color && !clear_depth && !clear_stencil) || !ensure_frame_open()) return;
    if (clear_depth && g_vk.bound_fbo == 0 && g_vk.scene_open && g_vk.scene.upscaler) keep_scene_depth(); // the game clears it before its HUD
    ensure_rendering_begun();
    if (!g_vk.rendering_active) return;

    VkClearAttachment clears[2]{};
    uint32_t count = 0;
    if (clear_color && g_vk.active.color_format != VK_FORMAT_UNDEFINED) {
        clears[count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        std::memcpy(clears[count].clearValue.color.float32, color, 4 * sizeof(float));
        ++count;
    }
    VkImageAspectFlags aspect = 0;
    if (clear_depth && g_vk.active.depth_format != VK_FORMAT_UNDEFINED) aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (clear_stencil && format_has_stencil(g_vk.active.depth_format)) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (aspect != 0) {
        clears[count].aspectMask = aspect;
        clears[count].clearValue.depthStencil = {std::clamp(depth, 0.0f, 1.0f), stencil};
        ++count;
    }
    if (count == 0) return;
    const VkClearRect rect{{{0, 0}, g_vk.active.extent}, 0, 1};
    vkCmdClearAttachments(g_vk.frames[g_vk.frame_idx].cmd, count, clears, 1, &rect);
}

void set_vulkan_viewport(float x, float y, float width, float height, float min_depth, float max_depth) {
    const VkViewport vp{x, y, width, height, min_depth, max_depth};
    if (std::memcmp(&vp, &g_vk.viewport, sizeof(vp)) == 0) return;
    g_vk.viewport = vp;
    g_vk.viewport_dirty = true;
}

void set_vulkan_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height) {
    g_vk.scissor = {{x, y}, {width, height}};
    g_vk.scissor_set = true;
}

void bind_vulkan_framebuffer(uint32_t fbo_id, uint32_t color_tex_id, uint32_t depth_tex_id,
                             uint32_t /*width*/, uint32_t /*height*/) {
    if (!g_vk.initialized) return;
    if (g_vk.bound_fbo == fbo_id && g_vk.bound_fbo_color_tex == color_tex_id && g_vk.bound_fbo_depth_tex == depth_tex_id) return;
    if (g_vk.frame_active) {
        end_rendering_if_active();
        if (g_vk.bound_fbo != 0) {
            // What was just drawn (the shadow map) is sampled next.
            const VkCommandBuffer cmd = g_vk.frames[g_vk.frame_idx].cmd;
            for (VulkanTexture* tex : {fbo_attachment(g_vk.bound_fbo_color_tex, false), fbo_attachment(g_vk.bound_fbo_depth_tex, true)}) {
                if (tex && tex->layout != VK_IMAGE_LAYOUT_UNDEFINED) {
                    transition_texture(cmd, *tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                }
            }
        }
    }
    g_vk.bound_fbo = fbo_id;
    g_vk.bound_fbo_color_tex = color_tex_id;
    g_vk.bound_fbo_depth_tex = depth_tex_id;
}

void set_vulkan_exposure(float light) { g_vk.exposure = light; }

void set_vulkan_color_grading(float brightness_mul, float contrast_mul, float saturation_mul) {
    g_vk.color_grade[0] = brightness_mul;
    g_vk.color_grade[1] = contrast_mul;
    g_vk.color_grade[2] = saturation_mul;
}

void set_vulkan_scene_quality(int msaa, int scale, int upscaler, int quality, float sharpness) {
    g_vk.scene_requested = gfx::scene_quality_from_settings(msaa, scale, upscaler, quality);
    const gfx::SceneQuality fallback = gfx::scene_quality_from_settings(msaa, scale);
    if (fallback != g_vk.scene_fallback && !g_vk.scene.upscaler) g_vk.scene_built_extent = {}; // it is what is drawn: made again
    g_vk.scene_fallback = fallback;
    g_vk.upscaler_sharpness = sharpness;
}
void set_vulkan_content_rect(int32_t x, int32_t y, int32_t width, int32_t height) { g_vk.content = {x, y, width, height}; }
void set_vulkan_stochastic_mode(int mode) { g_vk.stochastic_mode = mode; }
void set_vulkan_anisotropy(int max_anisotropy) { g_vk.max_anisotropy = std::clamp(max_anisotropy, 1, 16); }

void set_vulkan_texture_stochastic(uint32_t tex_id, bool enabled) {
    if (const auto it = g_vk.textures.find(tex_id); it != g_vk.textures.end()) it->second->stochastic = enabled;
}

void end_vulkan_frame_and_present(uint32_t sync_interval) {
    if (!ensure_frame_open()) return;
    bind_vulkan_framebuffer(0, 0, 0, 0, 0);
    resolve_vulkan_scene(); // when the frame had no HUD to end the scene before
    if (!g_vk.main_cleared) ensure_rendering_begun(); // a frame nothing drew to is black
    draw_frame_overlays();
    // The game presents its own frames while it loads: the bar goes over them.
    if (g_vk.loading_bar_active && !g_vk.video_overlay_active && g_vk.main_extent.width >= 64 && g_vk.main_extent.height >= 64) {
        ensure_rendering_begun();
        for (const gfx::LoadingBarRect& r :
             gfx::loading_bar_rects(g_vk.main_extent.width, g_vk.main_extent.height, g_vk.loading_bar_progress)) {
            if (r.w <= 0 || !g_vk.rendering_active) continue;
            VkClearAttachment clear{};
            clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            std::memcpy(clear.clearValue.color.float32, r.color, sizeof(r.color));
            const VkClearRect rect{{{r.x, r.y}, {static_cast<uint32_t>(r.w), static_cast<uint32_t>(r.h)}}, 0, 1};
            vkCmdClearAttachments(g_vk.frames[g_vk.frame_idx].cmd, 1, &clear, 1, &rect);
        }
    }
    end_rendering_if_active();
    take_screenshot();

    FrameContext& f = g_vk.frames[g_vk.frame_idx];
    if (g_vk.image_acquired) finish_swapchain_image(f.cmd);
    g_vk.frame_active = false;
    if (submit_frame(f) && g_vk.image_acquired) present_image();
    g_vk.image_acquired = false;

    if (sync_interval != g_vk.current_sync_interval) {
        g_vk.current_sync_interval = sync_interval;
        if (!g_vk.offscreen_only) g_vk.targets_dirty = true;
    }
    g_vk.frame_idx = (g_vk.frame_idx + 1) % kFramesInFlight;
    ++g_vk.total_frames;
}

void set_vulkan_loading_bar(bool active, float progress) {
    g_vk.loading_bar_active = active;
    g_vk.loading_bar_progress = std::clamp(progress, 0.0f, 1.0f);
}

void present_vulkan_loading_bar(float progress) {
    set_vulkan_loading_bar(true, progress);
    if (!g_vk.initialized || g_vk.frame_active || g_vk.main_extent.width < 64 || g_vk.main_extent.height < 64) return;
    // The current vsync mode: another one would build a new swapchain on every step of the bar.
    end_vulkan_frame_and_present(g_vk.current_sync_interval);
}

void shutdown_vulkan() {
    if (g_vk.device) {
        vkDeviceWaitIdle(g_vk.device);
        if (g_vk.initialized) lcs::ui_overlay::shutdown();
        g_vk.frame_active = false;
        g_vk.rendering_active = false;
        g_vk.initialized = false;
        destroy_all_pipelines();
        retire_postprocess_targets();
        retire_scene_targets();
        destroy_upscaler();
        destroy_all_resources();
        destroy_swapchain();
        destroy_frame_contexts();
        destroy_shared_pipeline_layout();
        save_and_destroy_pipeline_cache();
        destroy_allocator();
        vkDestroyDevice(g_vk.device, nullptr);
        g_vk.device = VK_NULL_HANDLE;
    }
    if (g_vk.surface) vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, nullptr);
    g_vk.surface = VK_NULL_HANDLE;
    if (g_vk.debug_messenger) {
        vkDestroyDebugUtilsMessengerEXT(g_vk.instance, g_vk.debug_messenger, nullptr);
        g_vk.debug_messenger = VK_NULL_HANDLE;
        std::cout << "[Vulkan] Validation: " << g_vk.validation_errors.load() << " errors, "
                  << g_vk.validation_warnings.load() << " warnings.\n" << std::flush;
    }
    if (g_vk.instance) vkDestroyInstance(g_vk.instance, nullptr);
    g_vk.instance = VK_NULL_HANDLE;
    g_vk.physical_device = VK_NULL_HANDLE;
    g_vk.initialized = false;
    g_vk.thumbnail_pending = false;
}

bool is_vulkan_initialized() { return g_vk.initialized; }
bool is_vulkan_device_lost() { return g_vk.device_lost; }

void set_vulkan_screenshot_request(const char* filepath) {
    if (filepath && filepath[0] != '\0') g_vk.screenshot_path = filepath;
}

void set_vulkan_pre_overlay_hook(std::function<void()> hook) { g_vk.pre_overlay_hook = std::move(hook); }

bool capture_vulkan_thumbnail(uint32_t out_w, uint32_t out_h,
                              std::function<void(std::vector<uint8_t>&&, uint32_t, uint32_t)> done) {
    if (!g_vk.frame_active || g_vk.thumbnail_pending || !done || out_w == 0 || out_h == 0) return false;
    if (std::this_thread::get_id() != g_vk.render_thread) return false;
    if (g_vk.video_overlay_active || g_vk.loading_bar_active || g_vk.bound_fbo != 0) return false;
    resolve_vulkan_scene();
    if (!g_vk.main_cleared) ensure_rendering_begun();
    const MainTarget main = main_target();
    g_vk.thumbnail_pending = record_readback(
        main.image, *main.layout, g_vk.swapchain_format, g_vk.main_extent.width, g_vk.main_extent.height,
        [out_w, out_h, content = g_vk.content, done = std::move(done)](const ReadbackJob& job) {
            g_vk.thumbnail_pending = false;
            const gfx::PixelRect src = gfx::picture_rect(job.width, job.height, content);
            const uint32_t w = std::min(out_w, static_cast<uint32_t>(src.w)), h = std::min(out_h, static_cast<uint32_t>(src.h));
            done(box_downscale(job, src, w, h), w, h);
        });
    return g_vk.thumbnail_pending;
}

} // namespace lcs::graphics::vulkan

#endif // LCS_ENABLE_VULKAN
