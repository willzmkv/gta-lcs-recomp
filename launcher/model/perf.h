// Real numbers for the performance panel: what the game takes from this PC with the chosen settings - measured (the
// "Measure performance" benchmark, perf_bench.ini, or the last time it was played, perf_last.ini: both written by
// lcs.exe, src/core/perf_log.cpp) or, before that, estimated from a measurement of the reference PC scaled to this
// one's processor and graphics card and to the settings' weight - and what this PC is doing now (read from the
// system about once a second on a thread of its own).
#pragma once

#include "settings/settings.h"

#include <filesystem>
#include <string>

namespace launcher::perf
{
    struct Live
    {
        bool valid = false;
        float cpuPercent = -1;   // all the processor's cores
        float gpuPercent = -1;   // the busiest engine of the graphics card (3D, compute, copy...); -1: not read
        double ramUsedGb = 0, ramTotalGb = 0;
        double vramUsedGb = -1, vramTotalGb = 0; // the card's own memory; -1: not read
        std::string cpuName, gpuName;
    };

    // The latest sample. Sampling starts on the first call and stops a few seconds after the last one.
    Live live();

    // a measured run of the game: its frame rate, what it took from the PC and the settings it ran with
    struct Session
    {
        bool valid = false;
        std::string error;  // the benchmark couldn't measure: no_gameplay, timeout, too_short
        long long time = 0; // when it was written (Unix seconds)
        float seconds = 0, avgFps = 0, low1Fps = 0, avgMs = 0, p99Ms = 0;
        float cpuPct = -1, gpuPct = -1; // the game process's share (benchmark only)
        int ramMb = 0, vramMb = 0;
        std::string api, gpu;
        int width = 0, height = 0;
        lcs::settings::RuntimeSettings settings; // the ones that weigh, as it ran
    };

    // perf_last.ini / perf_bench.ini in the game's folder, read again when they change
    const Session &lastSession(const std::filesystem::path &gameDir);
    const Session &benchResult(const std::filesystem::path &gameDir);

    // what the game is expected to take with these settings on this PC
    struct Expected
    {
        bool valid = false;
        bool measured = false;   // these very settings were measured on this PC
        bool fromThisPc = false; // estimated from a measurement on this PC (other settings)
        long long measuredAt = 0;
        float fps = 0, low1 = 0, frameMs = 0;
        float cpuPct = 0, gpuPct = 0; // of the whole processor / the graphics card
        double ramGb = 0, vramGb = 0;
        bool capped = false;     // held by the frame limit or V-Sync
    };
    Expected expected(const lcs::settings::RuntimeSettings &s, const std::filesystem::path &gameDir, float refreshHz);

    // the reference PC the estimates start from (its parts, for the panel's words)
    const char *referencePc();
}
