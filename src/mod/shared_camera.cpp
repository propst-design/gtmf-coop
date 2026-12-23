#include "shared_camera.h"
#include "lockstep.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <intrin.h>

namespace gtmf::shared_camera {

DistanceFn real_distance = nullptr;
VisibleFn  real_visible  = nullptr;

namespace {

constexpr uintptr_t RVA_CAMERA_VTABLE = 0xEC9B0, RVA_DISTANCE = 0x43D50, RVA_VISIBLE = 0x45230; // basic_render
constexpr size_t    SLOT_DISTANCE = 0xD0, SLOT_VISIBLE = 0xD8;
constexpr float     SHARED_DISTANCE = 20.0f; // closer than every pose limit in adv_physic (28, 40, 50, 60, 80 m)

uintptr_t g_table = 0, g_units_begin = 0, g_units_end = 0;

bool shared(const void* caller) {
    const auto a = reinterpret_cast<uintptr_t>(caller);
    return a >= g_units_begin && a < g_units_end && coop::LockstepManager::instance().is_lockstep_active();
}

float __fastcall Detour_Distance(void* camera, const float* point) {
    return shared(_ReturnAddress()) ? SHARED_DISTANCE : real_distance(camera, point);
}

int __fastcall Detour_Visible(void* camera, const float* point, float radius) {
    return shared(_ReturnAddress()) ? 0 : real_visible(camera, point, radius);
}

} // namespace

bool install(uintptr_t render, uintptr_t physic) {
    if (g_table) return true;
    if (!render || !physic) return false;
    auto* slots = reinterpret_cast<uintptr_t*>(render + RVA_CAMERA_VTABLE);
    if (slots[SLOT_DISTANCE / 8] != render + RVA_DISTANCE || slots[SLOT_VISIBLE / 8] != render + RVA_VISIBLE) {
        LOG_WARN("Shared camera: unexpected camera table in basic_render, unit poses may differ between PCs");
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
    g_table = reinterpret_cast<uintptr_t>(slots);
    LOG_INFO("Unit poses ignore the local camera in co-op: %s", ok ? "on" : "INCOMPLETE");
    return ok;
}

void remove() {
    if (!g_table) return;
    auto* slots = reinterpret_cast<void*>(g_table);
    if (real_distance) hook::swap_vtable_slot(slots, SLOT_DISTANCE, reinterpret_cast<void*>(real_distance), nullptr, true);
    if (real_visible)  hook::swap_vtable_slot(slots, SLOT_VISIBLE, reinterpret_cast<void*>(real_visible), nullptr, true);
    g_table = 0;
}

} // namespace gtmf::shared_camera
