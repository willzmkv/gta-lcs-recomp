#pragma once

#include <functional>
#include <vector>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
} // namespace lcs::cpu

namespace lcs::game {

// LCS_DIAG_DISTANT_TEST="punch,shoot,..." (verification rig): what a player and the missions do to the distant cars and
// people. The list of tests is at the top of the .cpp; the totals come from distant_check_report().
struct DistantTestFrame {
    const lcs::cpu::ElfImage& image;
    lcs::cpu::DynarmicCore& cpu;
    bool in_cutscene, in_gameplay;
    std::function<void(int vk, bool down)> hold;
    std::function<void(const char* path)> picture;
};
// One frame of it. True when the list is over.
bool distant_test_tick(const DistantTestFrame& f);

} // namespace lcs::game
