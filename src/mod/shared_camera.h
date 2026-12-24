#pragma once
#include <cstdint>

// The game saves work on soldiers who are far from the local camera or off screen: no aiming sway, simpler poses, or no
// animation at all. But sight lines start at a soldier's head, and the pose moves the head, so where each player looked
// changed who could see whom. In lockstep the unit code (adv_physic) always gets the same answers on both PCs: near,
// in view and drawn in full detail last frame. Everything else still sees the real camera.
namespace gtmf::shared_camera {
using DistanceFn = float(__fastcall*)(void* camera, const float* point);
using VisibleFn  = int(__fastcall*)(void* camera, const float* point, float radius); // 0 in view, 1 at the edge, 2 hidden
extern DistanceFn real_distance;
extern VisibleFn  real_visible;
bool install(uintptr_t basic_render, uintptr_t adv_render, uintptr_t adv_physic); // idempotent
void remove();
}
