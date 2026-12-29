#include "core/perf_log.h"

#include "game/lcs_trainer.h"
#include "settings/settings.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#if defined(LCS_PLATFORM_LINUX)
#include <sys/resource.h>
#include <unistd.h>
#endif
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif
#include <dxgi1_6.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "psapi.lib")
#endif

namespace lcs::perf {

namespace {

using Clock = std::chrono::steady_clock;

// frame times in 0.1 ms steps up to 250 ms; a longer frame is a load or a stall, not the game's pace
constexpr int kBuckets = 2500;
constexpr double kBucketMs = 0.1;
constexpr double kStallMs = 250.0;

struct Session {
    std::array<uint32_t, kBuckets> hist{};
    uint64_t frames = 0;
    double total_ms = 0.0;
    std::string api;
    uint32_t width = 0, height = 0;
};

// what the process takes from the PC over the benchmark's measured stretches
struct Usage {
    double cpu_busy_s = 0.0, wall_s = 0.0; // the process's CPU time over the stretches' wall time
    double gpu_pct_sum = 0.0;
    int gpu_samples = 0;
    uint64_t ram_peak = 0, vram_peak = 0;
    std::string gpu_name;
};

std::mutex g_lock;
Session g_session;
Clock::time_point g_last{};
bool g_have_last = false;
double g_since_write_ms = 0.0;
bool g_atexit = false;
bool g_finished = false;

const bool g_bench = [] {
    const char* e = std::getenv("LCS_BENCHMARK");
    return e && e[0] == '1';
}();
bool g_bench_on = false;
Usage g_usage;
std::string g_bench_error;

#if defined(LCS_PLATFORM_WINDOWS)
uint64_t file_time(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

struct StretchStart {
    Clock::time_point wall;
    uint64_t cpu = 0; // 100 ns
};
StretchStart g_stretch;
PDH_HQUERY g_query = nullptr;
PDH_HCOUNTER g_engines = nullptr;

uint64_t process_cpu_100ns() {
    FILETIME c{}, e{}, k{}, u{};
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0;
    return file_time(k) + file_time(u);
}

// this process's share of the graphics card: each engine type summed over its instances, the busiest type
double process_gpu_pct() {
    if (!g_query || PdhCollectQueryData(g_query) != ERROR_SUCCESS) return -1.0;
    DWORD size = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(g_engines, PDH_FMT_DOUBLE, &size, &count, nullptr) != PDH_MORE_DATA) return -1.0;
    std::vector<BYTE> buf(size);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
    if (PdhGetFormattedCounterArrayW(g_engines, PDH_FMT_DOUBLE, &size, &count, items) != ERROR_SUCCESS) return -1.0;
    const std::wstring me = L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
    std::vector<std::pair<std::wstring, double>> types;
    for (DWORD i = 0; i < count; ++i) {
        const std::wstring name = items[i].szName ? items[i].szName : L"";
        if (name.find(me) == std::wstring::npos || items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
        const size_t at = name.find(L"engtype_");
        const std::wstring type = at == std::wstring::npos ? name : name.substr(at);
        auto it = std::find_if(types.begin(), types.end(), [&](const auto& t) { return t.first == type; });
        if (it == types.end()) types.push_back({type, items[i].FmtValue.doubleValue});
        else it->second += items[i].FmtValue.doubleValue;
    }
    double best = 0.0;
    for (const auto& t : types) best = std::max(best, t.second);
    return std::min(100.0, best);
}

// this process's memory and video memory now (the high-performance card, the one the renderers take)
void sample_memory(Usage& u) {
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) u.ram_peak = std::max<uint64_t>(u.ram_peak, pmc.WorkingSetSize);
    IDXGIFactory6* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory6), reinterpret_cast<void**>(&factory)))) return;
    IDXGIAdapter1* adapter = nullptr;
    if (SUCCEEDED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, __uuidof(IDXGIAdapter1),
                                                      reinterpret_cast<void**>(&adapter)))) {
        IDXGIAdapter3* a3 = nullptr;
        if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&a3)))) {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
                u.vram_peak = std::max<uint64_t>(u.vram_peak, info.CurrentUsage);
            a3->Release();
        }
        if (u.gpu_name.empty()) {
            DXGI_ADAPTER_DESC1 d{};
            if (SUCCEEDED(adapter->GetDesc1(&d))) {
                char name[256] = {};
                WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof(name), nullptr, nullptr);
                u.gpu_name = name;
            }
        }
        adapter->Release();
    }
    factory->Release();
}
#elif defined(LCS_PLATFORM_LINUX)
struct StretchStart {
    Clock::time_point wall;
    double cpu_s = 0.0;
};
StretchStart g_stretch;

double process_cpu_seconds() {
    rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0.0;
    return (ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) +
           (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1e-6;
}

void sample_memory(Usage& u) {
    rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0 && ru.ru_maxrss > 0) {
        u.ram_peak = std::max<uint64_t>(u.ram_peak, static_cast<uint64_t>(ru.ru_maxrss) * 1024ULL);
    }
}
#endif

// the frame time below which `fraction` of the frames fall
double percentile_ms(const Session& s, double fraction) {
    const uint64_t want = static_cast<uint64_t>(static_cast<double>(s.frames) * fraction);
    uint64_t seen = 0;
    for (int i = 0; i < kBuckets; ++i) {
        seen += s.hist[i];
        if (seen > want) return (i + 0.5) * kBucketMs;
    }
    return kStallMs;
}

void write_locked() {
    const Session& s = g_session;
    const std::filesystem::path path = g_bench ? "perf_bench.ini" : "perf_last.ini";
    const std::filesystem::path tmp = path.string() + ".tmp";
    const bool enough = s.frames >= 120 && s.total_ms >= (g_bench ? 5000.0 : 10000.0);
    // LCS_SHADER_WARMUP=1 (the launcher's shader cache): the tour only fills build/shaders/dxbc_cache.bin, the
    // player's measured performance stays as it was
    if (g_bench && std::getenv("LCS_SHADER_WARMUP")) return;
    if (!g_bench) {
        if (!enough) return; // under 10 s of play says nothing
        // a test run (hidden window, scripted input) is not the player's PC at play
        if (const char* hidden = std::getenv("LCS_HIDDEN_WINDOW"); hidden && hidden[0] == '1') return;
    }
    const auto& cfg = lcs::settings::get();
    {
        std::ofstream out(tmp, std::ios::trunc | std::ios::binary);
        if (!out) return;
        char line[160];
        out << (g_bench ? "# lcs.exe's benchmark (src/core/perf_log.cpp), read by the launcher's performance panel\n"
                        : "# lcs.exe's last session (src/core/perf_log.cpp), read by the launcher's performance panel\n");
        out << "time=" << static_cast<long long>(std::time(nullptr)) << "\n";
        const std::string error = g_bench && !enough && g_bench_error.empty() ? std::string("too_short") : g_bench_error;
        if (!error.empty()) out << "error=" << error << "\n";
        if (enough) {
            const double avg_ms = s.total_ms / static_cast<double>(s.frames);
            const double p99_ms = percentile_ms(s, 0.99);
            const double p50_ms = percentile_ms(s, 0.50);
            std::snprintf(line, sizeof(line), "seconds=%.0f\n", s.total_ms / 1000.0);
            out << line << "frames=" << s.frames << "\n";
            std::snprintf(line, sizeof(line), "avg_fps=%.1f\nlow1_fps=%.1f\n", 1000.0 / avg_ms, 1000.0 / p99_ms);
            out << line;
            std::snprintf(line, sizeof(line), "avg_ms=%.2f\np50_ms=%.2f\np99_ms=%.2f\n", avg_ms, p50_ms, p99_ms);
            out << line;
        }
#if defined(LCS_PLATFORM_WINDOWS)
        if (g_bench && g_usage.wall_s > 0.0) {
            SYSTEM_INFO si{};
            GetSystemInfo(&si);
            const double cores = std::max<DWORD>(1, si.dwNumberOfProcessors);
            std::snprintf(line, sizeof(line), "cpu_pct=%.1f\n", 100.0 * g_usage.cpu_busy_s / (g_usage.wall_s * cores));
            out << line;
            if (g_usage.gpu_samples > 0) {
                std::snprintf(line, sizeof(line), "gpu_pct=%.1f\n", g_usage.gpu_pct_sum / g_usage.gpu_samples);
                out << line;
            }
            out << "ram_mb=" << (g_usage.ram_peak >> 20) << "\n"
                << "vram_mb=" << (g_usage.vram_peak >> 20) << "\n"
                << "gpu=" << g_usage.gpu_name << "\n";
        }
#elif defined(LCS_PLATFORM_LINUX)
        if (g_bench && g_usage.wall_s > 0.0) {
            const long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
            const double cores = static_cast<double>(ncpu > 0 ? ncpu : 1);
            std::snprintf(line, sizeof(line), "cpu_pct=%.1f\n", 100.0 * g_usage.cpu_busy_s / (g_usage.wall_s * cores));
            out << line;
            out << "ram_mb=" << (g_usage.ram_peak >> 20) << "\n";
        }
#endif
        out << "api=" << s.api << "\n"
            << "width=" << s.width << "\n"
            << "height=" << s.height << "\n"
            << "fps_limit=" << cfg.display_fps << "\n"
            << "vsync=" << cfg.display_vsync << "\n"
            << "msaa=" << cfg.display_msaa << "\n"
            << "scale=" << cfg.display_scale << "\n"
            << "upscaler=" << cfg.display_upscaler << "\n"
            << "upscale_quality=" << cfg.upscale_quality << "\n"
            << "aniso=" << cfg.display_aniso << "\n"
            << "hd_radius=" << cfg.world_hd_radius << "\n"
            << "view_distance=" << cfg.view_distance << "\n"
            << "detail_distance=" << cfg.detail_distance << "\n"
            << "population_distance=" << cfg.population_distance << "\n"
            << "traffic_density=" << cfg.traffic_density << "\n"
            << "ped_density=" << cfg.ped_density << "\n"
            << "streaming_memory=" << cfg.streaming_memory << "\n"
            << "ipad_shadows=" << cfg.ipad_shadows << "\n"
            << "stochastic_textures=" << cfg.stochastic_textures << "\n"
            << "ps2_pipeline=" << cfg.ps2_pipeline << "\n"
            << "renderer=" << (std::string_view(s.api) == "Vulkan" ? 1 : 0) << "\n"; // the one that ran, not the one asked for
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) std::filesystem::remove(tmp, ec);
}

} // namespace

void frame_presented(const char* api, uint32_t width, uint32_t height) {
    const Clock::time_point now = Clock::now();
    const bool counting = g_bench ? g_bench_on : lcs::game::LCSTrainer::instance().is_in_gameplay();
    std::lock_guard<std::mutex> lock(g_lock);
    if (!g_atexit) {
        g_atexit = true;
        std::atexit(flush);
    }
    const double ms = g_have_last ? std::chrono::duration<double, std::milli>(now - g_last).count() : 0.0;
    g_last = now;
    g_have_last = true;
    if (!counting || ms <= 0.0 || ms >= kStallMs) return;
    Session& s = g_session;
    s.hist[std::clamp(static_cast<int>(ms / kBucketMs), 0, kBuckets - 1)]++;
    s.frames++;
    s.total_ms += ms;
    s.api = api ? api : "";
    s.width = width;
    s.height = height;
    g_since_write_ms += ms;
    if (!g_bench && g_since_write_ms >= 30000.0) {
        g_since_write_ms = 0.0;
        write_locked();
    }
}

void flush() {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_bench && g_finished) return; // the benchmark wrote its result already
    write_locked();
}

bool benchmark() { return g_bench; }

void bench_measure(bool on) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (!g_bench || on == g_bench_on) return;
    g_bench_on = on;
#if defined(LCS_PLATFORM_WINDOWS)
    if (on) {
        if (!g_query && PdhOpenQueryW(nullptr, 0, &g_query) == ERROR_SUCCESS)
            PdhAddEnglishCounterW(g_query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &g_engines);
        if (g_query) PdhCollectQueryData(g_query); // the stretch's start: utilization is the average up to the next collect
        g_stretch = {Clock::now(), process_cpu_100ns()};
    } else {
        g_usage.wall_s += std::chrono::duration<double>(Clock::now() - g_stretch.wall).count();
        g_usage.cpu_busy_s += static_cast<double>(process_cpu_100ns() - g_stretch.cpu) / 1e7;
        const double gpu = process_gpu_pct();
        if (gpu >= 0.0) {
            g_usage.gpu_pct_sum += gpu;
            g_usage.gpu_samples++;
        }
        sample_memory(g_usage);
    }
#elif defined(LCS_PLATFORM_LINUX)
    if (on) {
        g_stretch = {Clock::now(), process_cpu_seconds()};
    } else {
        g_usage.wall_s += std::chrono::duration<double>(Clock::now() - g_stretch.wall).count();
        g_usage.cpu_busy_s += std::max(0.0, process_cpu_seconds() - g_stretch.cpu_s);
        sample_memory(g_usage);
    }
#endif
}

void bench_finish(const std::string& error) {
    if (!g_bench) return;
    bench_measure(false);
    std::lock_guard<std::mutex> lock(g_lock);
    g_bench_error = error;
    write_locked();
    g_finished = true;
}

} // namespace lcs::perf
