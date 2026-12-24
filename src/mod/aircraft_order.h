#pragma once
#include <cstdint>

// Two aircraft within a metre of each other steer apart, and the one at the higher memory ADDRESS picks the side.
// Addresses differ between PCs, so in co-op the units' creation ids decide instead.
namespace gtmf::aircraft_order {
bool install(uintptr_t adv_physic); // idempotent
void remove();
}
