#pragma once
#include <cstdint>

// An order given without options leaves the options of its new record (speed, formation, wait and fire flags)
// uninitialised: the game copies whatever was on the stack. In co-op they get the game's own default values.
namespace gtmf::order_defaults {
bool install(uintptr_t adv_game); // idempotent
void remove();
}
