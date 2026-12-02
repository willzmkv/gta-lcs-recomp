#pragma once

#include <cstdint>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
} // namespace lcs::cpu

namespace lcs::game {

// LCS_PROFILE=1: the host time the world and model batches took, split into preparing the list (reading the game's
// draw calls, the textures, the sort) and emitting it (the GL calls into RenderBridge, translated to D3D12 / Vulkan)
struct BatchedProfile {
    uint64_t world_prep_ns = 0, world_emit_ns = 0, model_prep_ns = 0, model_emit_ns = 0;
};
extern BatchedProfile g_bf_prof;

// Native x64 host fast-path replacement for BatchedWorld::C_WorldRenderManager::Render
// and BatchedModel::C_DeferredBatchManager::Render. Eliminates Dynarmic JIT execution,
// per-draw RB-tree lookups, Rockstar's redundant VAO glBindBuffer bug, and redundant
// texture/shader-state calls while dispatching directly into RenderBridge.
class LcsBatchedFast {
public:
    static LcsBatchedFast& instance();

    void initialize(const lcs::cpu::ElfImage& image_game,
                    lcs::cpu::DynarmicCore& cpu,
                    uint64_t load_bias);

private:
    LcsBatchedFast() = default;
    ~LcsBatchedFast();
    LcsBatchedFast(const LcsBatchedFast&) = delete;
    LcsBatchedFast& operator=(const LcsBatchedFast&) = delete;

    struct Impl;
    Impl* m_impl = nullptr;
};

} // namespace lcs::game
