// Vulkan as AMD's FSR DLL calls it off Windows (graphics/fsr/pe_loader.h): the functions under the Windows calling convention.
#pragma once

#include "graphics/fsr/pe_loader.h"

#include <volk.h>

namespace lcs::graphics::fsrvk
{
#ifdef LCS_HAVE_PE_LOADER
    void *import(const char *name);          // vulkan-1.dll's function, or null when it has no wrapper or the driver has none
    PFN_vkGetDeviceProcAddr deviceProcAddr(); // for the DLL only: it has the ms_abi whatever its type says
#else
    inline PFN_vkGetDeviceProcAddr deviceProcAddr() { return vkGetDeviceProcAddr; }
#endif
}
