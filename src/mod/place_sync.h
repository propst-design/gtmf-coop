#pragma once
#include <cstdint>

// Shared deployment: squad placement made with the mouse or the deployment buttons bypasses i_tactics orders and
// calls i_aiplacer / i_divisions directly. In co-op those calls are captured, sent as lockstep events and executed
// on both PCs on the same turn.
namespace gtmf::place_sync {
void install(void* intereff, uintptr_t adv_interf_base);                       // idempotent
bool dispatch(void* intereff, const uint8_t* data, uint32_t len, bool battle); // true if the event was ours
}
