#include "perf.h"

#include "hardware.h"

#include "graphics/fsr/motion.h" // (the upscaler's sizes)
#include "settings/settings_io.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#pragma comment(lib, "pdh.lib")
#endif

namespace fs = std::filesystem;

namespace launcher::perf
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        std::mutex g_lock;
        Live g_live;
        std::atomic<long long> g_lastAsked{0}; // steady clock, ms
        std::atomic<bool> g_running{false};

        long long nowMs()
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
        }

#ifdef _WIN32
        uint64_t fileTime(const FILETIME &f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

        std::string cpuBrand()
        {
            HKEY key = nullptr;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &key) !=
                ERROR_SUCCESS)
                return {};
            wchar_t buf[256] = {};
            DWORD size = sizeof(buf);
            std::string out;
            if (RegQueryValueExW(key, L"ProcessorNameString", nullptr, nullptr, reinterpret_cast<BYTE *>(buf), &size) ==
                ERROR_SUCCESS)
            {
                const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
                if (n > 1)
                {
                    out.assign(size_t(n - 1), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, buf, -1, out.data(), n, nullptr, nullptr);
                }
            }
            RegCloseKey(key);
            while (!out.empty() && out.back() == ' ')
                out.pop_back();
            return out;
        }

        // the counters of one wildcard path, summed per instance name prefix (an engine: "pid_..._engtype_3D")
        struct Counter
        {
            PDH_HCOUNTER h = nullptr;
            bool add(PDH_HQUERY q, const wchar_t *path) { return PdhAddEnglishCounterW(q, path, 0, &h) == ERROR_SUCCESS; }
            std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> items(std::vector<BYTE> &buf) const
            {
                DWORD size = 0, count = 0;
                if (!h || PdhGetFormattedCounterArrayW(h, PDH_FMT_DOUBLE, &size, &count, nullptr) != PDH_MORE_DATA)
                    return {};
                buf.resize(size);
                auto *arr = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buf.data());
                if (PdhGetFormattedCounterArrayW(h, PDH_FMT_DOUBLE, &size, &count, arr) != ERROR_SUCCESS)
                    return {};
                return {arr, arr + count};
            }
        };

        void sampler()
        {
            const HardwareInfo hw = probeHardware();
            {
                std::lock_guard<std::mutex> lock(g_lock);
                g_live.cpuName = cpuBrand();
                g_live.gpuName = hw.gpuName;
                g_live.vramTotalGb = double(hw.vramMb) / 1024.0;
            }
            // the graphics card's engines and its own memory, as Task Manager reads them
            PDH_HQUERY query = nullptr;
            Counter engines, memory;
            if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS)
            {
                engines.add(query, L"\\GPU Engine(*)\\Utilization Percentage");
                memory.add(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage");
                PdhCollectQueryData(query);
            }
            FILETIME idle0{}, kernel0{}, user0{};
            GetSystemTimes(&idle0, &kernel0, &user0);
            std::vector<BYTE> buf;
            for (int tick = 0; nowMs() - g_lastAsked.load() < 4000; ++tick)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(tick == 0 ? 300 : 1000)); // the first soon
                Live s;
                FILETIME idle{}, kernel{}, user{};
                if (GetSystemTimes(&idle, &kernel, &user))
                {
                    const uint64_t di = fileTime(idle) - fileTime(idle0);
                    const uint64_t dt = (fileTime(kernel) - fileTime(kernel0)) + (fileTime(user) - fileTime(user0));
                    if (dt > 0)
                        s.cpuPercent = float(100.0 * double(dt - std::min(di, dt)) / double(dt));
                    idle0 = idle, kernel0 = kernel, user0 = user;
                }
                MEMORYSTATUSEX ms{};
                ms.dwLength = sizeof(ms);
                if (GlobalMemoryStatusEx(&ms))
                {
                    s.ramTotalGb = double(ms.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
                    s.ramUsedGb = double(ms.ullTotalPhys - ms.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
                }
                if (query && PdhCollectQueryData(query) == ERROR_SUCCESS)
                {
                    // each engine type's load is the sum over the processes using it; the card's load is the busiest
                    struct Sum
                    {
                        std::wstring type;
                        double value;
                    };
                    std::vector<Sum> sums;
                    for (const auto &it : engines.items(buf))
                    {
                        if (it.FmtValue.CStatus != ERROR_SUCCESS)
                            continue;
                        const std::wstring name = it.szName ? it.szName : L"";
                        const size_t at = name.find(L"engtype_");
                        const std::wstring type = at == std::wstring::npos ? name : name.substr(at);
                        auto found = std::find_if(sums.begin(), sums.end(), [&](const Sum &x) { return x.type == type; });
                        if (found == sums.end())
                            sums.push_back({type, it.FmtValue.doubleValue});
                        else
                            found->value += it.FmtValue.doubleValue;
                    }
                    if (!sums.empty())
                    {
                        double best = 0;
                        for (const Sum &x : sums)
                            best = std::max(best, x.value);
                        s.gpuPercent = float(std::min(100.0, best));
                    }
                    double used = -1;
                    for (const auto &it : memory.items(buf))
                        if (it.FmtValue.CStatus == ERROR_SUCCESS)
                            used = std::max(used, it.FmtValue.doubleValue); // the busiest adapter: the game's card
                    if (used >= 0)
                        s.vramUsedGb = used / (1024.0 * 1024.0 * 1024.0);
                }
                std::lock_guard<std::mutex> lock(g_lock);
                s.cpuName = g_live.cpuName;
                s.gpuName = g_live.gpuName;
                s.vramTotalGb = g_live.vramTotalGb;
                s.valid = true;
                g_live = s;
            }
            if (query)
                PdhCloseQuery(query);
            g_running = false;
        }
#else
        std::string cpuBrand()
        {
            std::ifstream in("/proc/cpuinfo");
            for (std::string line; std::getline(in, line);)
                if (line.rfind("model name", 0) == 0 && line.find(':') != std::string::npos)
                    return line.substr(line.find(':') + 2);
            return {};
        }

        // Linux: /proc/stat and /proc/meminfo; the graphics card isn't read
        void sampler()
        {
            auto cpuTimes = [](uint64_t &idle, uint64_t &total) {
                std::ifstream in("/proc/stat");
                std::string cpu;
                uint64_t v[8] = {};
                in >> cpu >> v[0] >> v[1] >> v[2] >> v[3] >> v[4] >> v[5] >> v[6] >> v[7];
                idle = v[3] + v[4];
                total = 0;
                for (uint64_t x : v)
                    total += x;
            };
            {
                std::lock_guard<std::mutex> lock(g_lock);
                std::ifstream in("/proc/cpuinfo");
                for (std::string line; std::getline(in, line);)
                    if (line.rfind("model name", 0) == 0 && line.find(':') != std::string::npos)
                    {
                        g_live.cpuName = line.substr(line.find(':') + 2);
                        break;
                    }
            }
            uint64_t idle0 = 0, total0 = 0;
            cpuTimes(idle0, total0);
            while (nowMs() - g_lastAsked.load() < 4000)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1000));
                Live s;
                uint64_t idle = 0, total = 0;
                cpuTimes(idle, total);
                if (total > total0)
                    s.cpuPercent = float(100.0 * double((total - total0) - std::min(idle - idle0, total - total0)) /
                                         double(total - total0));
                idle0 = idle, total0 = total;
                std::ifstream mem("/proc/meminfo");
                double totalKb = 0, availKb = 0;
                for (std::string key; mem >> key;)
                {
                    double value = 0;
                    std::string unit;
                    mem >> value >> unit;
                    if (key == "MemTotal:")
                        totalKb = value;
                    else if (key == "MemAvailable:")
                        availKb = value;
                }
                s.ramTotalGb = totalKb / (1024.0 * 1024.0);
                s.ramUsedGb = (totalKb - availKb) / (1024.0 * 1024.0);
                std::lock_guard<std::mutex> lock(g_lock);
                s.cpuName = g_live.cpuName;
                s.valid = true;
                g_live = s;
            }
            g_running = false;
        }
#endif

        // this PC's parts, read once (the processor's name beside the probe's)
        struct HwInfo
        {
            std::string cpuName, gpuName;
            uint64_t vramMb = 0;
            bool integrated = false;
            int threads = 0;
        };
        const HwInfo &hardware()
        {
            static const HwInfo k = [] {
                const HardwareInfo h = probeHardware();
                HwInfo i;
                i.cpuName = cpuBrand();
                i.gpuName = h.gpuName;
                i.vramMb = h.vramMb;
                i.integrated = h.integrated;
                i.threads = h.threads;
                return i;
            }();
            return k;
        }

        struct CachedFile
        {
            Session session;
            fs::file_time_type stamp{};
            fs::path path;
            bool read = false;
        };

        // a perf_*.ini: the numbers, and the settings it ran with under the game's own keys
        Session parseSession(const fs::path &path)
        {
            static const std::pair<const char *, const char *> kSettingKeys[] = {
                {"fps_limit", "display.fps"},
                {"vsync", "display.vsync"},
                {"msaa", "display.msaa"},
                {"scale", "display.scale"},
                {"upscaler", "display.upscaler"},
                {"upscale_quality", "display.upscale_quality"},
                {"aniso", "display.aniso"},
                {"hd_radius", "world.hd_radius"},
                {"view_distance", "world.view_distance"},
                {"detail_distance", "world.detail_distance"},
                {"population_distance", "world.population_distance"},
                {"traffic_density", "world.traffic_density"},
                {"ped_density", "world.ped_density"},
                {"streaming_memory", "world.streaming_memory"},
                {"ipad_shadows", "graphics.ipad_shadows"},
                {"stochastic_textures", "graphics.stochastic_textures"},
                {"ps2_pipeline", "ps2.pipeline"},
                {"renderer", "display.renderer"},
            };
            Session s;
            std::ifstream in(path);
            for (std::string line; std::getline(in, line);)
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                const size_t eq = line.find('=');
                if (line.empty() || line[0] == '#' || eq == std::string::npos)
                    continue;
                const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
                const double v = std::atof(value.c_str());
                if (key == "time") s.time = std::atoll(value.c_str());
                else if (key == "error") s.error = value;
                else if (key == "seconds") s.seconds = float(v);
                else if (key == "avg_fps") s.avgFps = float(v);
                else if (key == "low1_fps") s.low1Fps = float(v);
                else if (key == "avg_ms") s.avgMs = float(v);
                else if (key == "p99_ms") s.p99Ms = float(v);
                else if (key == "cpu_pct") s.cpuPct = float(v);
                else if (key == "gpu_pct") s.gpuPct = float(v);
                else if (key == "ram_mb") s.ramMb = int(v);
                else if (key == "vram_mb") s.vramMb = int(v);
                else if (key == "api") s.api = value;
                else if (key == "gpu") s.gpu = value;
                else if (key == "width") s.width = int(v);
                else if (key == "height") s.height = int(v);
                else
                    for (const auto &[file, ini] : kSettingKeys)
                        if (key == file)
                            lcs::settings::set_key(s.settings, ini, value);
            }
            s.valid = s.error.empty() && s.avgFps > 0 && s.seconds > 0;
            return s;
        }

        const Session &cached(CachedFile &c, const fs::path &path)
        {
            std::error_code ec;
            const fs::file_time_type stamp = fs::last_write_time(path, ec);
            if (ec)
            {
                c = CachedFile{};
                return c.session;
            }
            if (c.read && c.path == path && c.stamp == stamp)
                return c.session;
            c.session = parseSession(path);
            c.path = path;
            c.stamp = stamp;
            c.read = true;
            return c.session;
        }
        CachedFile g_last, g_bench;

        // ---- the estimate ------------------------------------------------------------------------------------------
        // Measured on the reference PC (Ryzen 7 5800X, Radeon RX 7700 XT, 48 GB; 1280x720; the benchmark's tour,
        // uncapped; 2026-12-02): the game runs on one core (the ARM64 JIT and the draw submission), ~1.07 cores busy
        // whatever the settings, so a frame is that core's time; the graphics card stays under 12 %. Fitted to five
        // runs (low 3.85 ms, defaults 5.01, everything up 9.46, that with HD radius 0 8.50), within their +-7 % noise:
        // the crowd (population distance squared times the densities) weighs most, then the HD radius. Memory
        // re-measured after the fix of an 8 GB table the renderer had grown by mistake (9.5 GB -> 1.5 GB in use).
        // Anti-aliasing and the internal resolution: seven short runs on 2026-12-23 (one each), the card's time being its
        // load times the frame time.
        struct Calib
        {
            float c0, aHd, bDist, kCrowd;                 // the main core, ms
            float g0, gShadows, gPs2, gMsaa2, gMsaa4, gMsaa8, gScale, refPixels; // the graphics card, ms at refPixels
            float lowRatio;                               // 1% low / average
            float coresUsed;                              // cores kept busy, uncapped
            float ramBaseMb, ramPerHdMb, vramBaseMb, vramPerHdMb, vramPerSampleMb;
        };
        constexpr Calib kCalib = {
            3.61f, 0.32f, 0.39f, 4.49f,
            0.26f, 0.15f, 0.15f, 0.11f, 0.13f, 0.16f, 0.15f, 1280.0f * 720.0f,
            0.58f,
            1.07f,
            1430.0f, 30.0f, 2362.0f, 115.0f, 8.5f,
        };

        // the reference PC's main-core time per frame with these settings
        float cpuMsRef(const lcs::settings::RuntimeSettings &s)
        {
            const float pop = float(s.population_distance) / 100.0f;
            const float dens = float(s.traffic_density + s.ped_density) / 200.0f;
            const float dist = float(s.view_distance + s.detail_distance) / 200.0f;
            return kCalib.c0 + kCalib.aHd * float(s.world_hd_radius) + kCalib.bDist * dist + kCalib.kCrowd * pop * pop * dens;
        }
        // the reference PC's graphics card time per frame with these settings at this many pixels
        float gpuMsRef(const lcs::settings::RuntimeSettings &s, float pixels)
        {
            // FSR draws a smaller picture, without MSAA. Its own work is not in the estimate: it was not measured.
            const float scale = s.display_upscaler ? 1.0f / lcs::graphics::fsr::quality_ratio(s.upscale_quality) : float(std::max(1, s.display_scale));
            const float extra = scale * scale - 1.0f; // window-sized pictures more
            const float msaa = s.display_upscaler ? 0.0f : s.display_msaa >= 8 ? kCalib.gMsaa8 : s.display_msaa >= 4 ? kCalib.gMsaa4 : s.display_msaa >= 2 ? kCalib.gMsaa2 : 0.0f;
            return (kCalib.g0 + kCalib.gShadows * float(s.ipad_shadows) + kCalib.gPs2 * float(s.ps2_pipeline) +
                    kCalib.gScale * extra + msaa * scale * scale) * pixels / kCalib.refPixels;
        }

        // how much faster than the reference this PC's processor runs one thread, and its graphics card: from their
        // names (common models), else a guess (threads; the card's own memory)
        bool has(const std::string &hay, const char *needle)
        {
            std::string a = hay, b = needle;
            for (char &c : a)
                c = char(std::tolower((unsigned char)c));
            for (char &c : b)
                c = char(std::tolower((unsigned char)c));
            return a.find(b) != std::string::npos;
        }
        float cpuScale(const std::string &name, int threads)
        {
            static const std::pair<const char *, float> kTable[] = {
                {"9950x", 1.45f}, {"9900x", 1.42f}, {"9700x", 1.40f}, {"9600x", 1.38f}, {"9800x3d", 1.38f},
                {"7950x", 1.32f}, {"7900x", 1.30f}, {"7800x3d", 1.18f}, {"7700x", 1.28f}, {"7700", 1.24f}, {"7600x", 1.26f},
                {"7600", 1.22f}, {"8700g", 1.18f}, {"8600g", 1.12f}, {"7840", 1.12f}, {"7640", 1.06f},
                {"5950x", 1.03f}, {"5900x", 1.02f}, {"5800x3d", 0.98f}, {"5800x", 1.0f}, {"5700x", 0.96f}, {"5600x", 0.97f},
                {"5600", 0.93f}, {"5700g", 0.92f}, {"5600g", 0.89f}, {"5500", 0.86f}, {"5800h", 0.90f}, {"5600h", 0.86f},
                {"3950x", 0.82f}, {"3900x", 0.82f}, {"3700x", 0.80f}, {"3600", 0.78f}, {"3400g", 0.70f}, {"2700x", 0.70f},
                {"2600", 0.66f}, {"1600", 0.58f},
                {"14900k", 1.42f}, {"14700k", 1.36f}, {"14600k", 1.30f}, {"13900k", 1.40f}, {"13700k", 1.34f}, {"13600k", 1.28f},
                {"13400", 1.12f}, {"12900k", 1.30f}, {"12700k", 1.25f}, {"12600k", 1.20f}, {"12400", 1.10f}, {"12100", 1.06f},
                {"11900k", 1.08f}, {"11700k", 1.04f}, {"11400", 0.95f}, {"10900k", 0.92f}, {"10700k", 0.90f}, {"10400", 0.80f},
                {"9900k", 0.88f}, {"9700k", 0.86f}, {"9600k", 0.82f}, {"9400", 0.74f}, {"8700k", 0.82f}, {"8700", 0.78f},
                {"8400", 0.70f}, {"7700k", 0.76f}, {"6700k", 0.70f}, {"4790k", 0.62f},
                {"core ultra 9", 1.32f}, {"core ultra 7", 1.25f}, {"core ultra 5", 1.15f},
            };
            for (const auto &[k, v] : kTable)
                if (has(name, k))
                    return v;
            return threads >= 16 ? 0.95f : threads >= 12 ? 0.9f : threads >= 8 ? 0.8f : threads >= 4 ? 0.62f : 0.5f;
        }
        float gpuScale(const std::string &name, uint64_t vramMb, bool integrated)
        {
            static const std::pair<const char *, float> kTable[] = {
                {"rtx 5090", 3.0f}, {"rtx 5080", 2.2f}, {"rtx 5070 ti", 1.85f}, {"rtx 5070", 1.5f}, {"rtx 5060", 1.0f},
                {"rtx 4090", 2.3f}, {"rtx 4080", 1.8f}, {"rtx 4070 ti", 1.45f}, {"rtx 4070 super", 1.3f}, {"rtx 4070", 1.12f},
                {"rtx 4060 ti", 0.85f}, {"rtx 4060", 0.68f}, {"rtx 3090", 1.2f}, {"rtx 3080", 1.08f}, {"rtx 3070", 0.86f},
                {"rtx 3060 ti", 0.72f}, {"rtx 3060", 0.55f}, {"rtx 3050", 0.38f}, {"rtx 2080", 0.7f}, {"rtx 2070", 0.6f},
                {"rtx 2060", 0.48f}, {"gtx 1660", 0.36f}, {"gtx 1650", 0.24f}, {"gtx 1080", 0.46f}, {"gtx 1070", 0.38f},
                {"gtx 1060", 0.27f}, {"gtx 1050", 0.15f},
                {"rx 9070 xt", 1.85f}, {"rx 9070", 1.6f}, {"rx 7900 xtx", 1.85f}, {"rx 7900", 1.55f}, {"rx 7800", 1.22f},
                {"rx 7700", 1.0f}, {"rx 7600", 0.68f}, {"rx 6950", 1.28f}, {"rx 6900", 1.22f}, {"rx 6800", 1.08f},
                {"rx 6750", 0.82f}, {"rx 6700", 0.78f}, {"rx 6650", 0.62f}, {"rx 6600", 0.58f}, {"rx 6500", 0.3f},
                {"rx 5700", 0.58f}, {"rx 5600", 0.48f}, {"rx 580", 0.28f}, {"rx 570", 0.24f},
                {"arc b580", 0.8f}, {"arc a770", 0.78f}, {"arc a750", 0.7f}, {"arc a380", 0.26f},
                {"780m", 0.2f}, {"760m", 0.16f}, {"680m", 0.17f}, {"iris xe", 0.09f}, {"uhd", 0.04f},
                {"radeon(tm) graphics", 0.12f}, {"radeon graphics", 0.12f}, {"vega", 0.1f},
            };
            for (const auto &[k, v] : kTable)
                if (has(name, k))
                    return v;
            if (integrated || vramMb < 1024)
                return 0.08f;
            return std::clamp(float(vramMb) / 12288.0f * 0.75f, 0.2f, 1.2f);
        }
        float refCpuScale() { return cpuScale("Ryzen 7 5800X", 16); }
        float refGpuScale() { return gpuScale("Radeon RX 7700 XT", 12272, false); }

        // the game's screen size: lcs.conf (gtalcs/lcs.conf) width and height, else the last measurement's
        float screenPixels(const fs::path &gameDir, const Session &fallback)
        {
            int w = 0, h = 0;
            std::ifstream in(gameDir / "gtalcs" / "lcs.conf");
            for (std::string line; std::getline(in, line);)
            {
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                std::string key = line.substr(0, eq);
                key.erase(std::remove_if(key.begin(), key.end(), [](char c) { return c == ' ' || c == '\t'; }), key.end());
                if (key == "width")
                    w = std::atoi(line.c_str() + eq + 1);
                else if (key == "height")
                    h = std::atoi(line.c_str() + eq + 1);
            }
            if (w > 0 && h > 0)
                return float(w) * float(h);
            if (fallback.width > 0 && fallback.height > 0)
                return float(fallback.width) * float(fallback.height);
            return 1920.0f * 1080.0f;
        }

        bool sameWeight(const lcs::settings::RuntimeSettings &a, const lcs::settings::RuntimeSettings &b)
        {
            return a.display_timing == b.display_timing && a.display_fps == b.display_fps && a.display_vsync == b.display_vsync && a.display_msaa == b.display_msaa &&
                   a.display_scale == b.display_scale && a.display_upscaler == b.display_upscaler &&
                   a.upscale_quality == b.upscale_quality &&
                   a.world_hd_radius == b.world_hd_radius && a.view_distance == b.view_distance &&
                   a.detail_distance == b.detail_distance && a.population_distance == b.population_distance &&
                   a.traffic_density == b.traffic_density && a.ped_density == b.ped_density && a.ipad_shadows == b.ipad_shadows &&
                   a.ps2_pipeline == b.ps2_pipeline && a.stochastic_textures == b.stochastic_textures &&
                   a.display_renderer == b.display_renderer;
        }
    }

    Live live()
    {
        g_lastAsked = nowMs();
        if (!g_running.exchange(true))
            std::thread(sampler).detach();
        std::lock_guard<std::mutex> lock(g_lock);
        return g_live;
    }

    const Session &lastSession(const fs::path &gameDir) { return cached(g_last, gameDir / "perf_last.ini"); }
    const Session &benchResult(const fs::path &gameDir) { return cached(g_bench, gameDir / "perf_bench.ini"); }

    const char *referencePc() { return "Ryzen 7 5800X + Radeon RX 7700 XT"; }

    Expected expected(const lcs::settings::RuntimeSettings &s, const fs::path &gameDir, float refreshHz)
    {
        Expected e;
        const Session &bench = benchResult(gameDir);
        const Session &last = lastSession(gameDir);
        // the frame-rate ceiling these settings set: the limit, or the screen's rate with V-Sync
        float cap = s.display_timing == 0 ? 30.0f : s.display_fps > 0 ? float(s.display_fps) : 1e9f;
        if (s.display_vsync)
            cap = std::min(cap, refreshHz > 1 ? refreshHz : 60.0f);

        // the same settings measured on this PC: those numbers as they are (the benchmark first: it has the usage)
        for (const Session *m : {&bench, &last})
            if (m->valid && sameWeight(m->settings, s))
            {
                e.valid = e.measured = true;
                e.measuredAt = m->time;
                e.fps = m->avgFps;
                e.low1 = m->low1Fps;
                e.frameMs = m->avgMs;
                e.capped = e.fps >= cap * 0.95f;
                const Session &u = m->cpuPct >= 0 ? *m : bench;
                e.cpuPct = u.cpuPct >= 0 ? u.cpuPct : 0;
                e.gpuPct = u.gpuPct >= 0 ? u.gpuPct : 0;
                e.ramGb = u.ramMb / 1024.0;
                e.vramGb = u.vramMb / 1024.0;
                return e;
            }

        const HwInfo &hw = hardware();
        const float pixels = screenPixels(gameDir, bench.valid ? bench : last);
        float cpuMs = 0, gpuMs = 0, coresUncapped = kCalib.coresUsed;
        const float pcCpu = refCpuScale() / cpuScale(hw.cpuName, hw.threads);
        const float pcGpu = refGpuScale() / gpuScale(hw.gpuName, hw.vramMb, hw.integrated);
        if (bench.valid)
        {
            // this PC measured with other settings: its own times, moved by the settings' weight
            e.fromThisPc = true;
            e.measuredAt = bench.time;
            const float benchPixels = std::max(1.0f, float(bench.width) * float(bench.height));
            const float gpuBusy = bench.gpuPct >= 0 ? std::clamp(bench.gpuPct / 100.0f, 0.01f, 1.0f) : 0.1f;
            float benchCap = bench.settings.display_timing == 0 ? 30.0f
                             : bench.settings.display_fps > 0 ? float(bench.settings.display_fps) : 1e9f;
            if (bench.settings.display_vsync)
                benchCap = std::min(benchCap, refreshHz > 1 ? refreshHz : 60.0f);
            const bool benchCapped = bench.avgFps >= benchCap * 0.95f;
            // held by a cap, its frame time isn't the work: the reference's, moved to this PC, stands in
            const float benchCpuMs = benchCapped ? cpuMsRef(bench.settings) * pcCpu : bench.avgMs;
            cpuMs = benchCpuMs * cpuMsRef(s) / cpuMsRef(bench.settings);
            const float benchGpuMs = benchCapped ? gpuMsRef(bench.settings, benchPixels) * pcGpu : bench.avgMs * gpuBusy;
            gpuMs = benchGpuMs * gpuMsRef(s, pixels) / std::max(0.01f, gpuMsRef(bench.settings, benchPixels));
            if (bench.cpuPct >= 0 && !benchCapped)
                coresUncapped = bench.cpuPct / 100.0f * float(std::max(1, hw.threads));
        }
        else
        {
            // the reference PC's times, moved to this PC's parts and these settings
            cpuMs = cpuMsRef(s) * pcCpu;
            gpuMs = gpuMsRef(s, pixels) * pcGpu;
        }
        const float frameMs = std::max(cpuMs, gpuMs);
        const float uncapped = 1000.0f / std::max(0.1f, frameMs);
        e.valid = true;
        e.fps = std::min(uncapped, cap);
        e.capped = uncapped > cap;
        e.frameMs = 1000.0f / e.fps;
        e.low1 = std::min(e.fps, uncapped * kCalib.lowRatio);
        const float busy = e.fps / uncapped; // under a cap the game waits part of each frame
        e.cpuPct = std::min(100.0f, 100.0f * coresUncapped * busy / float(std::max(1, hw.threads)));
        e.gpuPct = std::min(100.0f, 100.0f * gpuMs * e.fps / 1000.0f);
        const float hd = float(s.world_hd_radius);
        e.ramGb = (kCalib.ramBaseMb + kCalib.ramPerHdMb * hd + float(s.streaming_memory - 128)) / 1024.0f;
        const float scale = float(std::max(1, s.display_scale));
        const float ratio = lcs::graphics::fsr::quality_ratio(s.upscale_quality);
        const float samples = s.display_upscaler ? 2.0f / (ratio * ratio) + 0.5f // (the scene, its motion and depth; the result)
                              : s.display_msaa > 1 || scale > 1.0f ? float(std::max(1, s.display_msaa)) * scale * scale : 0.0f;
        e.vramGb = (kCalib.vramBaseMb + kCalib.vramPerHdMb * hd + kCalib.vramPerSampleMb * samples * pixels / kCalib.refPixels) /
                   1024.0f;
        return e;
    }
}
