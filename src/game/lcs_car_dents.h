#pragma once

#include "game/dent_math.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// enhance.car_dents: a crash dents a car's body where it was hit.
void install_car_dents(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);
// A shotgun's pellet from `from` hit a vehicle at `point`, both in the world: the game does not tell where (lcs_tyres.cpp).
void dent_by_pellet(uint64_t vehicle, uint64_t point, const float* from);

namespace dents {

struct Body {
    uint64_t version = 0; // another number after every change, of any car
    uint64_t car = 0;     // another number for every car that was ever dented
    std::vector<Dent> dents;
};
struct Drawn {
    std::shared_ptr<const Body> body;
    std::array<float, 16> matrix{}; // the car's, as the draw was recorded: right, forward, up, position
};
inline std::atomic<bool> any{false}; // some car was dented: until then the renderer has nothing to look for
// For the renderer, on any thread: the car a draw belongs to, by the number in its texture parameters. Empty: none.
Drawn drawn(float number);

} // namespace dents
} // namespace lcs::game
