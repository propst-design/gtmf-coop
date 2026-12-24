#pragma once
#include <cstdint>

// How far a track's belt has rolled is kept within two links only by the code that DRAWS the track, so its rounding
// depends on what each PC looked at. When a track breaks, the physics starts from that number and it decides which
// wheels still touch the belt. In co-op it is therefore kept in range after every physics step, on both PCs.
namespace gtmf::track_belt {
bool install(uintptr_t adv_physic); // idempotent
void remove();
}
