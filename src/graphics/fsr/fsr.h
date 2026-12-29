// AMD FSR 3.1 and FSR 4.1 upscaling, through AMD's signed DLLs (third_party/fidelityfx): what the Vulkan and D3D12
// backends share. The same code as the VCS port's. The DLLs are loaded at the first question about them - on x86-64 Linux by the
// port's own loader (graphics/fsr/pe_loader.h); without them, or on a card they do not support, the upscalers are just not
// available.
#pragma once

#include "graphics/fsr/pe_loader.h"

// AMD's header marks its functions __declspec(dllexport) on every system; off Windows clang refuses the word. Nothing is
// linked against them (fsr.cpp takes them from the DLL), so it is left out there and the header stays AMD's own.
#ifndef _WIN32
#define __declspec(attribute)
#endif
#include "fidelityfx/api/include/ffx_api.h"
#ifndef _WIN32
#undef __declspec
#endif
#include "fidelityfx/api/include/ffx_api_types.h"

#include <functional>
#include <string>

namespace lcs::graphics::fsr
{
    enum class Version : uint8_t
    {
        Fsr3, // any card
        Fsr4, // the cards AMD supports it on (its neural network)
    };

    struct UpscaleDesc
    {
        Version version = Version::Fsr3;
        uint32_t renderWidth = 0, renderHeight = 0;
        uint32_t outputWidth = 0, outputHeight = 0;
        float jitterX = 0.0f, jitterY = 0.0f; // how far the picture was moved, render pixels, right / down
        float sharpness = 0.0f;               // 0..1, 0 = none
        float frameMs = 16.7f;
        float cameraNear = 0.1f, cameraFar = 1000.0f, cameraFovY = 1.0f; // the depth's 0 and 1 (metres); radians
        bool reset = false;     // nothing of the frames before (a cut)
        bool debugView = false; // FSR's own view of its inputs over the picture
    };

#ifdef LCS_HAVE_PE_LOADER // AMD's functions, under the convention the DLL was built for
    using CreateContext = LCS_MS_ABI ffxReturnCode_t (*)(ffxContext *, ffxCreateContextDescHeader *, const ffxAllocationCallbacks *);
    using DestroyContext = LCS_MS_ABI ffxReturnCode_t (*)(ffxContext *, const ffxAllocationCallbacks *);
    using Query = LCS_MS_ABI ffxReturnCode_t (*)(ffxContext *, ffxQueryDescHeader *);
    using Dispatch = LCS_MS_ABI ffxReturnCode_t (*)(ffxContext *, const ffxDispatchDescHeader *);
    using Imports = pe::Resolver;
#else
    using CreateContext = PfnFfxCreateContext;
    using DestroyContext = PfnFfxDestroyContext;
    using Query = PfnFfxQuery;
    using Dispatch = PfnFfxDispatch;
    using Imports = void *(*)(const char *name);
#endif

    // One of these per device, on its owner's thread.
    class Upscaler
    {
    public:
        // `loader`: the API's DLL beside the game ("amd_fidelityfx_loader_vk.dll"); `device`: what the version query takes
        // (VkDeviceContext * / ID3D12Device *); `backend`: the backend's create description, kept by the caller; `imports`:
        // off Windows, the graphics API's functions for the DLL
        Upscaler(const wchar_t *loader, void *device, ffxCreateContextDescHeader *backend, Imports imports = nullptr)
            : m_loader(loader), m_device(device), m_backend(backend), m_imports(imports)
        {
        }

        bool available(Version version);
        // The context for the description's version and sizes, made when they change; `idle`: called before one the GPU may
        // still be using is destroyed.
        bool prepare(const UpscaleDesc &d, const std::function<void()> &idle);
        // Records the upscaling into `commands`. `motion`: RG16F, where each pixel was a frame ago minus where it is, render
        // pixels without the jitter; `depth`: 0 = near. The images: the caller put them in the states they name.
        bool record(void *commands, const UpscaleDesc &d, const FfxApiResource &color, const FfxApiResource &depth,
                    const FfxApiResource &motion, const FfxApiResource &output);
        void destroy(); // the GPU is idle

    private:
        void load();

        const wchar_t *m_loader;
        void *m_device;
        ffxCreateContextDescHeader *m_backend;
        Imports m_imports;
        bool m_loaded = false;
        CreateContext m_create = nullptr;
        DestroyContext m_destroy = nullptr;
        Query m_query = nullptr;
        Dispatch m_dispatch = nullptr;
        uint64_t m_ids[2] = {}; // per Version: the provider's version id, 0 = not available
        std::string m_names[2];
        ffxContext m_context = nullptr;
        Version m_version = Version::Fsr3;
        uint32_t m_renderW = 0, m_renderH = 0, m_outputW = 0, m_outputH = 0;
        bool m_failed = false; // this version at these sizes: not tried again every frame
        bool m_first = false;
    };
}
