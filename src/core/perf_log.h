// The game's measured performance, for the launcher's performance panel. Every presented frame while the player is in
// the game (menus and loading screens left out) goes into a histogram, and perf_last.ini in the game's folder gets
// the average FPS, the 1% low, the frame times, the renderer, the resolution and the settings that weigh on them,
// every 30 seconds of play and at exit.
//
// LCS_BENCHMARK=1 (the launcher's "Measure performance", main.cpp's tour): only the stretches the tour marks are
// counted, and perf_bench.ini also gets what this process takes from the PC there: its share of the processor, its
// memory, its video memory and its share of the graphics card.
#pragma once

#include <cstdint>
#include <string>

namespace lcs::perf {

// RenderBridge::end_frame_and_present, once a frame. api: "Direct3D 12" / "Vulkan 1.4"; the surface's size.
void frame_presented(const char* api, uint32_t width, uint32_t height);

// Writes perf_last.ini (perf_bench.ini in a benchmark) now (exit; also registered with atexit on the first frame).
void flush();

// The benchmark: whether this run is one, a measured stretch starting or ending, and its result (error: why it
// couldn't measure, written instead of the numbers).
bool benchmark();
void bench_measure(bool on);
void bench_finish(const std::string& error = {});

} // namespace lcs::perf
