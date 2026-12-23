#pragma once
#include <cstdint>

// The engine keeps nearby shapes in a quadtree (basic_physic, i_pcs). The order in which a query lists them depends on
// when each PC last moved them between tiles, and collisions are resolved one by one in that order, so the two battles
// drift apart. In lockstep every list is sorted by the shapes' positions before the engine reads it.
namespace gtmf::tree_order {
bool install(uintptr_t basic_physic); // idempotent
void remove();
}
