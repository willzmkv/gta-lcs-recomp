#pragma once

#include <cstdint>
#include <cstring>

#if defined(LCS_PLATFORM_WINDOWS)
#include <windows.h>
#elif defined(LCS_PLATFORM_LINUX)
#include "core/win32_compat.h"
#endif

namespace lcs::game {

// Allocates a 4 KB RWX page within +-128 MB of near_va so single-instruction ARM64 `b` works.
inline uint8_t* alloc_near_stub_page(uint64_t near_va) {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    auto try_alloc = [](uint64_t addr) -> uint8_t* {
        void* p = VirtualAlloc(reinterpret_cast<void*>(addr), 0x1000,
                               MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!p) return nullptr;
        if (reinterpret_cast<uint64_t>(p) != addr) {  // Linux: a taken address gives a page elsewhere, out of `b`'s reach
            VirtualFree(p, 0, MEM_RELEASE);
            return nullptr;
        }
        std::memset(p, 0, 0x1000);
        return static_cast<uint8_t*>(p);
    };
    const uint64_t base_aligned = (near_va + 0x1000000ULL) & ~0xffffULL;
    for (uint64_t off = 0; off < 0x6000000ULL; off += 0x10000ULL) {
        if (auto* p = try_alloc(base_aligned + off)) return p;
    }
    for (uint64_t off = 0x1000000ULL; off < 0x7000000ULL; off += 0x10000ULL) {
        if (near_va <= off) break;
        if (auto* p = try_alloc((near_va - off) & ~0xffffULL)) return p;
    }
    return nullptr;
#else
    (void)near_va;
    return nullptr;
#endif
}

} // namespace lcs::game
