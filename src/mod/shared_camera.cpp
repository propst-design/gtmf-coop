#include "shared_camera.h"
#include "lockstep.h"
#include "self_test.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <intrin.h>

namespace gtmf::shared_camera {

DistanceFn real_distance = nullptr;
VisibleFn  real_visible  = nullptr;

namespace {

constexpr uintptr_t RVA_CAMERA_VTABLE = 0xED9D0, RVA_DISTANCE = 0x43F80, RVA_VISIBLE = 0x45460; // basic_render
constexpr size_t    SLOT_DISTANCE = 0xD0, SLOT_VISIBLE = 0xD8;
constexpr uintptr_t RVA_SCENE_VTABLE = 0xC0580, RVA_DRAWN = 0x43EF0, RVA_DETAIL = 0x46B60; // adv_render i_scenecplx
constexpr size_t    SLOT_DRAWN = 0x40, SLOT_DETAIL = 0x48;
constexpr uintptr_t RVA_EFFECTS_VTABLE = 0xC0358, RVA_NEAR = 0x350F0; // adv_render i_sre
constexpr size_t    SLOT_NEAR = 0x80;
constexpr uintptr_t RVA_BURNING_BEGIN = 0x1880E0, RVA_BURNING_END = 0x189646; // adv_physic: a vehicle's smoke and fire
constexpr float     SHARED_DISTANCE = 20.0f; // closer than every pose limit in adv_physic (28, 40, 50, 60, 80 m)

uintptr_t g_table = 0, g_scene = 0, g_effects = 0, g_units_begin = 0, g_units_end = 0;

bool shared(const void* caller) {
    const auto a = reinterpret_cast<uintptr_t>(caller);
    return a >= g_units_begin && a < g_units_end && coop::LockstepManager::instance().is_lockstep_active();
}

float __fastcall Detour_Distance(void* camera, const float* point) {
    return shared(_ReturnAddress()) ? SHARED_DISTANCE : real_distance(camera, point) + SELF_TEST_FAR;
}

int __fastcall Detour_Visible(void* camera, const float* point, float radius) {
    return shared(_ReturnAddress()) ? 0 : real_visible(camera, point, radius);
}

// The scene remembers what this PC drew in its last frame, and at which detail level (0 is the closest).
using DrawnFn  = bool(__fastcall*)(void* scene, uint32_t instance);
using DetailFn = int(__fastcall*)(void* scene, uint32_t instance, int* wanted);
DrawnFn  real_drawn  = nullptr;
DetailFn real_detail = nullptr;

bool __fastcall Detour_Drawn(void* scene, uint32_t instance) {
    return shared(_ReturnAddress()) ? true : real_drawn(scene, instance);
}

int __fastcall Detour_Detail(void* scene, uint32_t instance, int* wanted) {
    if (!shared(_ReturnAddress())) return real_detail(scene, instance, wanted);
    if (wanted) *wanted = 0;
    return 0;
}

// A burning vehicle sets the ground alight at its first smoke emitter that is near and in view of this PC's camera,
// or at its middle when there is none. The two spots are up to 4 m apart, and soldiers run from the fire.
using NearFn = bool(__fastcall*)(void* effects, uint32_t emitter, const float* point, float distance, float radius);
NearFn real_near = nullptr;

bool __fastcall Detour_Near(void* effects, uint32_t emitter, const float* point, float distance, float radius) {
    const auto a = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (a >= g_units_begin + RVA_BURNING_BEGIN && a < g_units_begin + RVA_BURNING_END &&
        coop::LockstepManager::instance().is_lockstep_active()) return true;
    return real_near(effects, emitter, point, distance, radius);
}

} // namespace

bool install(uintptr_t render, uintptr_t scene, uintptr_t physic) {
    if (g_table) return true;
    if (!render || !scene || !physic) return false;
    auto* slots = reinterpret_cast<uintptr_t*>(render + RVA_CAMERA_VTABLE);
    if (slots[SLOT_DISTANCE / 8] != render + RVA_DISTANCE || slots[SLOT_VISIBLE / 8] != render + RVA_VISIBLE) {
        LOG_WARN("Shared camera: unexpected camera table in basic_render, unit poses may differ between PCs");
        return false;
    }
    auto* drawn = reinterpret_cast<uintptr_t*>(scene + RVA_SCENE_VTABLE);
    if (drawn[SLOT_DRAWN / 8] != scene + RVA_DRAWN || drawn[SLOT_DETAIL / 8] != scene + RVA_DETAIL) {
        LOG_WARN("Shared camera: unexpected scene table in adv_render, unit poses may differ between PCs");
        return false;
    }
    auto* effects = reinterpret_cast<uintptr_t*>(scene + RVA_EFFECTS_VTABLE);
    if (effects[SLOT_NEAR / 8] != scene + RVA_NEAR) {
        LOG_WARN("Shared camera: unexpected effects table in adv_render, vehicle fires may differ between PCs");
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(physic);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(physic + dos->e_lfanew);
    g_units_begin = physic;
    g_units_end = physic + nt->OptionalHeader.SizeOfImage;
    bool ok = hook::swap_vtable_slot(slots, SLOT_DISTANCE, reinterpret_cast<void*>(&Detour_Distance),
                                     reinterpret_cast<void**>(&real_distance), true);
    ok &= hook::swap_vtable_slot(slots, SLOT_VISIBLE, reinterpret_cast<void*>(&Detour_Visible),
                                 reinterpret_cast<void**>(&real_visible), true);
    ok &= hook::swap_vtable_slot(drawn, SLOT_DRAWN, reinterpret_cast<void*>(&Detour_Drawn),
                                 reinterpret_cast<void**>(&real_drawn), true);
    ok &= hook::swap_vtable_slot(drawn, SLOT_DETAIL, reinterpret_cast<void*>(&Detour_Detail),
                                 reinterpret_cast<void**>(&real_detail), true);
    ok &= hook::swap_vtable_slot(effects, SLOT_NEAR, reinterpret_cast<void*>(&Detour_Near),
                                 reinterpret_cast<void**>(&real_near), true);
    g_effects = reinterpret_cast<uintptr_t>(effects);
    g_table = reinterpret_cast<uintptr_t>(slots);
    g_scene = reinterpret_cast<uintptr_t>(drawn);
    LOG_INFO("Unit poses and vehicle fires ignore the local camera in co-op: %s", ok ? "on" : "INCOMPLETE");
    return ok;
}

void remove() {
    if (!g_table) return;
    auto* slots = reinterpret_cast<void*>(g_table);
    if (real_distance) hook::swap_vtable_slot(slots, SLOT_DISTANCE, reinterpret_cast<void*>(real_distance), nullptr, true);
    if (real_visible)  hook::swap_vtable_slot(slots, SLOT_VISIBLE, reinterpret_cast<void*>(real_visible), nullptr, true);
    auto* drawn = reinterpret_cast<void*>(g_scene);
    if (real_drawn)  hook::swap_vtable_slot(drawn, SLOT_DRAWN, reinterpret_cast<void*>(real_drawn), nullptr, true);
    if (real_detail) hook::swap_vtable_slot(drawn, SLOT_DETAIL, reinterpret_cast<void*>(real_detail), nullptr, true);
    if (real_near) hook::swap_vtable_slot(reinterpret_cast<void*>(g_effects), SLOT_NEAR, reinterpret_cast<void*>(real_near), nullptr, true);
    g_table = g_scene = g_effects = 0;
}

} // namespace gtmf::shared_camera
