#include "core/crash_handler.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "settings/settings.h"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <iterator>
#include <string>
#include <system_error>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#else
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#endif

namespace lcs {
namespace {

std::atomic<bool> g_reporting{false};

// logs/ next to the game, or the temporary folder when the game's cannot be written to.
std::string report_base() {
    std::error_code ec;
    std::filesystem::path dir = "logs";
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path probe = dir / "crash_probe.tmp";
    if (std::FILE* f = std::fopen(probe.string().c_str(), "w")) {
        std::fclose(f);
        std::filesystem::remove(probe, ec);
    } else {
        dir = std::filesystem::temp_directory_path(ec);
    }
    char stamp[32] = "unknown";
    const std::time_t now = std::time(nullptr);
    if (const std::tm* tm = std::localtime(&now)) std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", tm);
    return (dir / (std::string("lcs_crash_") + stamp)).string();
}

void write_guest_state(std::FILE* f) {
    const auto* cpu = cpu::DynarmicCore::current();
    if (!cpu) {
        std::fprintf(f, "Guest: no game code on this thread\n");
        return;
    }
    // The program counter is only written back between JIT blocks: read it as "near here".
    const uint64_t pc = cpu->get_pc();
    std::fprintf(f, "Guest PC=0x%llx SP=0x%llx\n", static_cast<unsigned long long>(pc),
                 static_cast<unsigned long long>(cpu->get_sp()));
    if (pc >= 0x7f00200000ULL && pc < 0x7f00300000ULL) {
        const auto id = static_cast<uint32_t>((pc - 0x7f00200000ULL) / 8);
        std::fprintf(f, "Trampoline %u [%s]\n", id, cpu::HLEManager::instance().get_symbol_name(id).c_str());
    }
    for (size_t i = 0; i < 31; ++i) {
        std::fprintf(f, "X%-2zu=0x%016llx%s", i, static_cast<unsigned long long>(cpu->get_reg(i)), i % 4 == 3 ? "\n" : "  ");
    }
    std::fprintf(f, "\n");
}

// Returns the path of the report, empty when it could not be written.
template <class WriteDetails>
std::string write_text_report(const std::string& base, const char* reason, WriteDetails&& details) {
    const std::string path = base + ".txt";
    std::FILE* f = std::fopen(path.c_str(), "w");
    for (std::FILE* out : {f, stderr}) {
        if (!out) continue;
        std::fprintf(out, "[CRASH] %s\nVersion %s\n", reason, LCS_VERSION);
        details(out);
        write_guest_state(out);
        std::fflush(out);
    }
    if (f) std::fclose(f);
    return f ? path : std::string();
}

#if defined(LCS_PLATFORM_WINDOWS)

constexpr DWORD kHeapCorruption = 0xC0000374; // STATUS_HEAP_CORRUPTION
constexpr DWORD kFatalAppExit = 0x40000015;    // STATUS_FATAL_APP_EXIT
constexpr DWORD kCppException = 0xE06D7363;

bool is_fatal(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case EXCEPTION_IN_PAGE_ERROR:
        case kHeapCorruption:
            return true;
        default:
            return false;
    }
}

struct Module {
    HMODULE handle = nullptr;
    char path[MAX_PATH] = "?";
};

Module module_at(const void* address) {
    Module m;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(address, &mbi, sizeof(mbi)) && mbi.Type == MEM_IMAGE) {
        m.handle = static_cast<HMODULE>(mbi.AllocationBase);
        GetModuleFileNameA(m.handle, m.path, sizeof(m.path));
    }
    return m;
}

// module+offset of each caller, for the .pdb of the same build (told apart by its link time).
void write_native_stack(std::FILE* f, const CONTEXT& start) {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    std::fprintf(f, "Native stack (build %08lx):\n", nt->FileHeader.TimeDateStamp);
    CONTEXT c = start;
    for (int i = 0; i < 48 && c.Rip; ++i) {
        const Module m = module_at(reinterpret_cast<const void*>(c.Rip));
        const char* name = std::strrchr(m.path, '\\');
        std::fprintf(f, "  %s+0x%llx\n", name ? name + 1 : m.path,
                     static_cast<unsigned long long>(c.Rip - reinterpret_cast<uintptr_t>(m.handle)));
        DWORD64 image = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
        if (fn) {
            void* handler_data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler_data, &frame, nullptr);
        } else { // a leaf function, or a jump to a bad address: the return address is on top of the stack
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(reinterpret_cast<const void*>(c.Rsp), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) break;
            c.Rip = *reinterpret_cast<const DWORD64*>(c.Rsp);
            c.Rsp += 8;
        }
    }
}

void write_minidump(const std::string& path, EXCEPTION_POINTERS* ep) {
    HMODULE dbghelp = LoadLibraryExA("dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dbghelp) return;
    const auto write = reinterpret_cast<decltype(&MiniDumpWriteDump)>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    if (!write) return;
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), ep, FALSE};
    write(GetCurrentProcess(), GetCurrentProcessId(), file,
          static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo),
          &info, nullptr, nullptr);
    CloseHandle(file);
}

[[noreturn]] void finish(const std::string& report) {
    std::error_code ec;
    std::string text = "The game stopped because of an internal error.";
    if (!report.empty()) text += "\n\nA report was saved to:\n" + std::filesystem::absolute(report, ec).string();
    show_fatal_message(text.c_str());
    TerminateProcess(GetCurrentProcess(), 1);
    std::abort();
}

[[noreturn]] void report_and_exit(EXCEPTION_POINTERS* ep, const char* reason) {
    if (g_reporting.exchange(true)) Sleep(INFINITE); // another thread is already reporting
    CONTEXT here{};
    EXCEPTION_RECORD record{};
    EXCEPTION_POINTERS called{&record, &here};
    if (!ep) { // abort() or std::terminate: the way here is what matters
        RtlCaptureContext(&here);
        record.ExceptionCode = kFatalAppExit;
        record.ExceptionAddress = reinterpret_cast<void*>(here.Rip);
        ep = &called;
    }
    const std::string base = report_base();
    const std::string path = write_text_report(base, reason, [&](std::FILE* f) {
        const EXCEPTION_RECORD& r = *ep->ExceptionRecord;
        const Module m = module_at(r.ExceptionAddress);
        std::fprintf(f, "Code 0x%08lx at %s+0x%llx, thread %lu\n", r.ExceptionCode, m.path,
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(r.ExceptionAddress) -
                                                     reinterpret_cast<uintptr_t>(m.handle)),
                     GetCurrentThreadId());
        if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2) {
            std::fprintf(f, "%s of address 0x%llx\n",
                         r.ExceptionInformation[0] == 0 ? "Read" : r.ExceptionInformation[0] == 1 ? "Write" : "Execute",
                         static_cast<unsigned long long>(r.ExceptionInformation[1]));
        }
        const CONTEXT& c = *ep->ContextRecord;
        std::fprintf(f, "RIP=%llx RSP=%llx RAX=%llx RBX=%llx RCX=%llx RDX=%llx RSI=%llx RDI=%llx\n",
                     c.Rip, c.Rsp, c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi);
        write_native_stack(f, c);
    });
    write_minidump(base + ".dmp", ep);
    finish(path);
}

// Unwinding stops at the JIT's generated frames, so a fault below them never reaches the unhandled-exception
// filter: the process just disappears. The faults of HLE handlers and of what they call end in
// report_unhandled_native_fault; those of the memory callbacks are caught here, before any other handler, so
// only what our own image raises is claimed (drivers handle some of their faults themselves, and so does the
// JIT). A corrupted heap is never recovered from.
LONG CALLBACK vectored_handler(EXCEPTION_POINTERS* ep) {
    if (!is_fatal(ep->ExceptionRecord->ExceptionCode)) return EXCEPTION_CONTINUE_SEARCH;
    static const HMODULE self = GetModuleHandleA(nullptr);
    const Module m = module_at(ep->ExceptionRecord->ExceptionAddress);
    if (!m.handle) return EXCEPTION_CONTINUE_SEARCH;
    if (m.handle != self && ep->ExceptionRecord->ExceptionCode != kHeapCorruption) return EXCEPTION_CONTINUE_SEARCH;
    report_and_exit(ep, "Fatal fault");
}

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* ep) {
    report_and_exit(ep, "Unhandled exception");
}

void on_abort(int) {
    report_and_exit(nullptr, "abort()");
}

#else

[[noreturn]] void report_and_exit(int sig, const siginfo_t* info, const char* reason) {
    if (!g_reporting.exchange(true)) {
        write_text_report(report_base(), reason, [&](std::FILE* f) {
            if (info) std::fprintf(f, "Signal %d (%s) at address %p\n", sig, strsignal(sig), info->si_addr);
            void* frames[64];
            const int n = backtrace(frames, 64);
            std::fflush(f);
            backtrace_symbols_fd(frames, n, fileno(f));
        });
    }
    signal(sig, SIG_DFL);
    raise(sig);
    _exit(1);
}

void on_signal(int sig, siginfo_t* info, void*) {
    report_and_exit(sig, info, "Fatal signal");
}

#endif

[[noreturn]] void on_terminate() {
    std::string reason = "std::terminate";
    if (const auto ex = std::current_exception()) {
        try {
            std::rethrow_exception(ex);
        } catch (const std::exception& e) {
            reason += std::string(": uncaught ") + e.what();
        } catch (...) {
            reason += ": uncaught exception of unknown type";
        }
    } else {
        reason += " (joinable std::thread destroyed, or noexcept violated)";
    }
#if defined(LCS_PLATFORM_WINDOWS)
    report_and_exit(nullptr, reason.c_str());
#else
    report_and_exit(SIGABRT, nullptr, reason.c_str());
#endif
}

} // namespace

void show_fatal_message(const char* text) {
    std::fprintf(stderr, "[FATAL] %s\n", text);
    std::fflush(stderr);
#if defined(LCS_PLATFORM_WINDOWS)
    // Automated runs (hidden window, benchmark) must never wait for a click.
    if (std::getenv("LCS_HIDDEN_WINDOW") || std::getenv("LCS_DIAG_VERIFY")) return;
    wchar_t wide[2048];
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, static_cast<int>(std::size(wide))) > 0) {
        MessageBoxW(nullptr, wide, L"GTA: Liberty City Stories", MB_ICONERROR | MB_OK | MB_SETFOREGROUND);
    } else { // longer, or with a path in the system's own code page
        MessageBoxA(nullptr, text, "GTA: Liberty City Stories", MB_ICONERROR | MB_OK | MB_SETFOREGROUND);
    }
#endif
}

const char* player_text(const char* pt, const char* en) {
    if (lcs::settings::get().game_language == 7) return pt;
#if defined(LCS_PLATFORM_WINDOWS)
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE ? pt : en;
#else
    for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const char* e = std::getenv(name); e && *e) return std::strncmp(e, "pt", 2) == 0 ? pt : en;
    }
    return en;
#endif
}

#if defined(LCS_PLATFORM_WINDOWS)
long report_unhandled_native_fault(void* exception_pointers) {
    auto* ep = static_cast<EXCEPTION_POINTERS*>(exception_pointers);
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (!is_fatal(code) && code != kCppException) return EXCEPTION_CONTINUE_SEARCH;
    report_and_exit(ep, code == kCppException ? "Uncaught C++ exception" : "Fatal fault");
}
#endif

void install_crash_handler() {
    std::set_terminate(on_terminate);
#if defined(LCS_PLATFORM_WINDOWS)
    // Keeps some stack for the handler when the fault is a stack overflow (main thread).
    ULONG guarantee = 64 * 1024;
    SetThreadStackGuarantee(&guarantee);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    std::signal(SIGABRT, on_abort);
    AddVectoredExceptionHandler(1, vectored_handler);
    SetUnhandledExceptionFilter(unhandled_filter);
#else
    // Installed before the JIT, whose own SIGSEGV handler passes on the faults it does not recognise.
    struct sigaction sa {};
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, nullptr);
#endif
}

} // namespace lcs
