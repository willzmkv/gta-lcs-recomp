#if !defined(_WIN32)

#include "core/win32_compat.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>

namespace {

std::mutex g_alloc_mutex;
std::unordered_map<void*, size_t> g_alloc_sizes;
std::array<std::atomic<uint8_t>, 256> g_vk_down{};

int win_prot_to_posix(DWORD flProtect) {
    switch (flProtect & 0xFF) {
        case PAGE_NOACCESS:          return PROT_NONE;
        case PAGE_READONLY:          return PROT_READ;
        case PAGE_READWRITE:         return PROT_READ | PROT_WRITE;
        case PAGE_EXECUTE:           return PROT_EXEC;
        case PAGE_EXECUTE_READ:      return PROT_READ | PROT_EXEC;
        case PAGE_EXECUTE_READWRITE: return PROT_READ | PROT_WRITE | PROT_EXEC;
        default:                     return PROT_READ | PROT_WRITE;
    }
}

size_t page_size() {
    static const size_t ps = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    return ps ? ps : 4096;
}

size_t align_up(size_t val, size_t align) {
    return (val + align - 1) & ~(align - 1);
}

uintptr_t align_down(uintptr_t val, size_t align) {
    return val & ~(align - 1);
}

} // namespace

namespace lcs::platform {

void* map_at(uint64_t address, size_t size, int protection) {
    void* const wanted = reinterpret_cast<void*>(address);
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_FIXED_NOREPLACE
    flags |= MAP_FIXED_NOREPLACE;
#endif
    void* got = mmap(wanted, size, protection, flags, -1, 0);
    if (got == wanted) return got;
    if (got != MAP_FAILED) munmap(got, size); // an old kernel takes the address as a wish only
    std::fprintf(stderr, "[Memory] 0x%llx is already in use.\n", static_cast<unsigned long long>(address));
    return nullptr;
}

} // namespace lcs::platform

LPVOID VirtualAlloc(LPVOID lpAddress, SIZE_T dwSize, DWORD /*flAllocationType*/, DWORD flProtect) {
    if (dwSize == 0) return nullptr;
    const size_t ps = page_size();
    const size_t len = align_up(dwSize, ps);
    const int prot = win_prot_to_posix(flProtect);
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;

    void* result = MAP_FAILED;
    if (lpAddress != nullptr) {
        void* aligned_hint = reinterpret_cast<void*>(align_down(reinterpret_cast<uintptr_t>(lpAddress), ps));
#ifdef MAP_FIXED_NOREPLACE
        result = mmap(aligned_hint, len, prot, flags | MAP_FIXED_NOREPLACE, -1, 0);
        if (result == MAP_FAILED) {
            // Fall back to advisory hint if the exact address is unavailable.
            result = mmap(aligned_hint, len, prot, flags, -1, 0);
        }
#else
        result = mmap(aligned_hint, len, prot, flags, -1, 0);
#endif
    } else {
        result = mmap(nullptr, len, prot, flags, -1, 0);
    }

    if (result == MAP_FAILED) {
        return nullptr;
    }

    {
        std::lock_guard<std::mutex> lock(g_alloc_mutex);
        g_alloc_sizes[result] = len;
    }
    return result;
}

BOOL VirtualFree(LPVOID lpAddress, SIZE_T dwSize, DWORD /*dwFreeType*/) {
    if (!lpAddress) return FALSE;
    size_t len = dwSize;
    {
        std::lock_guard<std::mutex> lock(g_alloc_mutex);
        auto it = g_alloc_sizes.find(lpAddress);
        if (it != g_alloc_sizes.end()) {
            len = it->second;
            g_alloc_sizes.erase(it);
        }
    }
    if (len == 0) {
        len = page_size();
    }
    return munmap(lpAddress, len) == 0 ? TRUE : FALSE;
}

BOOL VirtualProtect(LPVOID lpAddress, SIZE_T dwSize, DWORD flNewProtect, DWORD* lpflOldProtect) {
    if (!lpAddress || dwSize == 0) return FALSE;
    const size_t ps = page_size();
    const uintptr_t start = align_down(reinterpret_cast<uintptr_t>(lpAddress), ps);
    const uintptr_t end = align_up(reinterpret_cast<uintptr_t>(lpAddress) + dwSize, ps);
    const int prot = win_prot_to_posix(flNewProtect);
    if (lpflOldProtect) {
        *lpflOldProtect = PAGE_EXECUTE_READWRITE;
    }
    return mprotect(reinterpret_cast<void*>(start), end - start, prot) == 0 ? TRUE : FALSE;
}

BOOL IsBadReadPtr(LPCVOID lp, SIZE_T ucb) {
    if (!lp) return TRUE;
    if (ucb == 0) return FALSE;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(lp);
    if (addr < 0x10000ULL) return TRUE;
    const size_t ps = page_size();
    const uintptr_t start = align_down(addr, ps);
    const uintptr_t end = align_up(addr + ucb, ps);
    // msync(MS_ASYNC) returns -1 with ENOMEM if any page in range is unmapped.
    if (msync(reinterpret_cast<void*>(start), end - start, MS_ASYNC) != 0 && errno == ENOMEM) {
        return TRUE;
    }
    return FALSE;
}

void Sleep(DWORD dwMilliseconds) {
    if (dwMilliseconds == 0) {
        std::this_thread::yield();
    } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(dwMilliseconds));
    }
}

DWORD GetCurrentThreadId() {
    return static_cast<DWORD>(syscall(SYS_gettid));
}

HANDLE GetCurrentThread() {
    return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentThreadId()));
}

BOOL SetThreadPriority(HANDLE /*hThread*/, int /*nPriority*/) {
    return TRUE;
}

DWORD GetTickCount() {
    return static_cast<DWORD>(GetTickCount64());
}

uint64_t GetTickCount64() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

BOOL QueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    if (!lpPerformanceCount) return FALSE;
    using namespace std::chrono;
    lpPerformanceCount->QuadPart = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    return TRUE;
}

BOOL QueryPerformanceFrequency(LARGE_INTEGER* lpFrequency) {
    if (!lpFrequency) return FALSE;
    lpFrequency->QuadPart = 1000000000LL;
    return TRUE;
}

void OutputDebugStringA(const char* lpOutputString) {
    if (lpOutputString) {
        std::fputs(lpOutputString, stderr);
    }
}

int MessageBoxA(HWND /*hWnd*/, const char* lpText, const char* lpCaption, UINT uType) {
    const char* title = lpCaption ? lpCaption : "GTA: Liberty City Stories";
    const char* body = lpText ? lpText : "";
    std::fprintf(stderr, "[MessageBox] %s: %s\n", title, body);
    Uint32 flags = (uType & MB_ICONERROR) ? SDL_MESSAGEBOX_ERROR : SDL_MESSAGEBOX_INFORMATION;
    SDL_ShowSimpleMessageBox(flags, title, body, nullptr);
    return 1;
}

SHORT GetAsyncKeyState(int vKey) {
    if (vKey < 0 || vKey >= 256) return 0;
    bool down = g_vk_down[vKey].load(std::memory_order_relaxed) != 0;
    if (!down) {
        if (vKey == VK_SHIFT) {
            down = (g_vk_down[VK_LSHIFT].load(std::memory_order_relaxed) != 0) ||
                   (g_vk_down[VK_RSHIFT].load(std::memory_order_relaxed) != 0);
        } else if (vKey == VK_CONTROL) {
            down = (g_vk_down[VK_LCONTROL].load(std::memory_order_relaxed) != 0) ||
                   (g_vk_down[VK_RCONTROL].load(std::memory_order_relaxed) != 0);
        } else if (vKey == VK_MENU) {
            down = (g_vk_down[VK_LMENU].load(std::memory_order_relaxed) != 0) ||
                   (g_vk_down[VK_RMENU].load(std::memory_order_relaxed) != 0);
        }
    }
    return down ? static_cast<SHORT>(0x8000) : 0;
}

SHORT GetKeyState(int vKey) {
    return GetAsyncKeyState(vKey);
}

UINT MapVirtualKeyA(UINT uCode, UINT /*uMapType*/) {
    return uCode;
}

int GetKeyNameTextA(LONG lParam, char* lpString, int cchSize) {
    if (!lpString || cchSize <= 0) return 0;
    int vk = static_cast<int>((lParam >> 16) & 0xFF);
    const char* name = nullptr;
    switch (vk) {
        case VK_BACK: name = "Backspace"; break;
        case VK_TAB: name = "Tab"; break;
        case VK_RETURN: name = "Enter"; break;
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: name = "Shift"; break;
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: name = "Ctrl"; break;
        case VK_MENU: case VK_LMENU: case VK_RMENU: name = "Alt"; break;
        case VK_CAPITAL: name = "Caps Lock"; break;
        case VK_ESCAPE: name = "Esc"; break;
        case VK_SPACE: name = "Space"; break;
        case VK_LEFT: name = "Left"; break;
        case VK_UP: name = "Up"; break;
        case VK_RIGHT: name = "Right"; break;
        case VK_DOWN: name = "Down"; break;
        case VK_INSERT: name = "Insert"; break;
        case VK_DELETE: name = "Delete"; break;
        case VK_HOME: name = "Home"; break;
        case VK_END: name = "End"; break;
        case VK_PRIOR: name = "Page Up"; break;
        case VK_NEXT: name = "Page Down"; break;
        default: break;
    }
    char buf[16]{};
    if (!name) {
        if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
            buf[0] = static_cast<char>(vk);
            buf[1] = '\0';
            name = buf;
        } else if (vk >= VK_F1 && vk <= VK_F12) {
            std::snprintf(buf, sizeof(buf), "F%d", vk - VK_F1 + 1);
            name = buf;
        } else {
            return 0;
        }
    }
    std::snprintf(lpString, static_cast<size_t>(cchSize), "%s", name);
    return static_cast<int>(std::strlen(lpString));
}

namespace lcs::platform {

void set_vk_state(int vk, bool down) {
    if (vk < 0 || vk >= 256) return;
    g_vk_down[vk].store(down ? 1 : 0, std::memory_order_relaxed);
    if (vk == VK_LSHIFT || vk == VK_RSHIFT) {
        bool any = g_vk_down[VK_LSHIFT].load(std::memory_order_relaxed) ||
                   g_vk_down[VK_RSHIFT].load(std::memory_order_relaxed);
        g_vk_down[VK_SHIFT].store(any ? 1 : 0, std::memory_order_relaxed);
    } else if (vk == VK_LCONTROL || vk == VK_RCONTROL) {
        bool any = g_vk_down[VK_LCONTROL].load(std::memory_order_relaxed) ||
                   g_vk_down[VK_RCONTROL].load(std::memory_order_relaxed);
        g_vk_down[VK_CONTROL].store(any ? 1 : 0, std::memory_order_relaxed);
    } else if (vk == VK_LMENU || vk == VK_RMENU) {
        bool any = g_vk_down[VK_LMENU].load(std::memory_order_relaxed) ||
                   g_vk_down[VK_RMENU].load(std::memory_order_relaxed);
        g_vk_down[VK_MENU].store(any ? 1 : 0, std::memory_order_relaxed);
    }
}

void clear_all_vk_states() {
    for (auto& s : g_vk_down) {
        s.store(0, std::memory_order_relaxed);
    }
}

int sdl_scancode_to_vk(int sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        return 'A' + (sc - SDL_SCANCODE_A);
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) {
        return '1' + (sc - SDL_SCANCODE_1);
    }
    if (sc == SDL_SCANCODE_0) return '0';
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) {
        return VK_F1 + (sc - SDL_SCANCODE_F1);
    }
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) {
        return VK_NUMPAD1 + (sc - SDL_SCANCODE_KP_1);
    }
    if (sc == SDL_SCANCODE_KP_0) return VK_NUMPAD0;
    switch (sc) {
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:   return VK_RETURN;
        case SDL_SCANCODE_ESCAPE:     return VK_ESCAPE;
        case SDL_SCANCODE_BACKSPACE:  return VK_BACK;
        case SDL_SCANCODE_TAB:        return VK_TAB;
        case SDL_SCANCODE_SPACE:      return VK_SPACE;
        case SDL_SCANCODE_CAPSLOCK:   return VK_CAPITAL;
        case SDL_SCANCODE_LSHIFT:     return VK_LSHIFT;
        case SDL_SCANCODE_RSHIFT:     return VK_RSHIFT;
        case SDL_SCANCODE_LCTRL:      return VK_LCONTROL;
        case SDL_SCANCODE_RCTRL:      return VK_RCONTROL;
        case SDL_SCANCODE_LALT:       return VK_LMENU;
        case SDL_SCANCODE_RALT:       return VK_RMENU;
        case SDL_SCANCODE_LGUI:       return VK_LWIN;
        case SDL_SCANCODE_RGUI:       return VK_RWIN;
        case SDL_SCANCODE_UP:         return VK_UP;
        case SDL_SCANCODE_DOWN:       return VK_DOWN;
        case SDL_SCANCODE_LEFT:       return VK_LEFT;
        case SDL_SCANCODE_RIGHT:      return VK_RIGHT;
        case SDL_SCANCODE_INSERT:     return VK_INSERT;
        case SDL_SCANCODE_DELETE:     return VK_DELETE;
        case SDL_SCANCODE_HOME:       return VK_HOME;
        case SDL_SCANCODE_END:        return VK_END;
        case SDL_SCANCODE_PAGEUP:     return VK_PRIOR;
        case SDL_SCANCODE_PAGEDOWN:   return VK_NEXT;
        case SDL_SCANCODE_PAUSE:      return VK_PAUSE;
        case SDL_SCANCODE_MINUS:      return VK_OEM_MINUS;
        case SDL_SCANCODE_EQUALS:     return VK_OEM_PLUS;
        case SDL_SCANCODE_LEFTBRACKET:return VK_OEM_4;
        case SDL_SCANCODE_RIGHTBRACKET:return VK_OEM_6;
        case SDL_SCANCODE_BACKSLASH:  return VK_OEM_5;
        case SDL_SCANCODE_SEMICOLON:  return VK_OEM_1;
        case SDL_SCANCODE_APOSTROPHE: return VK_OEM_7;
        case SDL_SCANCODE_GRAVE:      return VK_OEM_3;
        case SDL_SCANCODE_COMMA:      return VK_OEM_COMMA;
        case SDL_SCANCODE_PERIOD:     return VK_OEM_PERIOD;
        case SDL_SCANCODE_SLASH:      return VK_OEM_2;
        case SDL_SCANCODE_KP_MULTIPLY:return VK_MULTIPLY;
        case SDL_SCANCODE_KP_PLUS:    return VK_ADD;
        case SDL_SCANCODE_KP_MINUS:   return VK_SUBTRACT;
        case SDL_SCANCODE_KP_PERIOD:  return VK_DECIMAL;
        case SDL_SCANCODE_KP_DIVIDE:  return VK_DIVIDE;
        default:                      return 0;
    }
}

} // namespace lcs::platform

#endif // !defined(_WIN32)
