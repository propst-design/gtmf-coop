#pragma once
#include <cstdint>

// Smoke screens block line of sight: each puff sits in the collision world as an object. But their size, position and
// lifetime come from one random stream shared by ALL particles, and dust near the local camera draws from it too, so
// each PC ended up with its smoke in slightly different places. In lockstep these puffs get their own random numbers.
namespace gtmf::smoke_sync {
bool install(uintptr_t adv_render); // idempotent
void remove();
}
