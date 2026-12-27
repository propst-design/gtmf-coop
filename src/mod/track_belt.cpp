#include "track_belt.h"
#include "lockstep.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <cmath>
#include <cstring>

namespace gtmf::track_belt {
namespace {

constexpr uintptr_t RVA_ADVANCE = 0x5A410;           // moves one track's belt by one physics step
constexpr uintptr_t OFFSET = 0x16C, PITCH = 0x1A0;   // metres rolled, link length
// mov rax,rsp / mov [rax+18h],rbx / mov [rax+20h],rbp / push rsi / push rdi / push r14
constexpr uint8_t EXPECT[15] = { 0x48,0x8B,0xC4, 0x48,0x89,0x58,0x18, 0x48,0x89,0x68,0x20, 0x56, 0x57, 0x41,0x56 };

using AdvanceFn = void(__fastcall*)(uint8_t* track, float dt);
hook::InlineHook g_hook;

// Same range as the drawing code (adv_physic+0x136CEB). A second pass must change nothing, or drawing would still matter.
float in_range(float rolled, float pitch) {
    const float two = pitch + pitch;
    if (!std::isfinite(rolled) || !(two > 0.0f)) return 0.0f;
    float r = std::fmod(rolled, two);
    if (r < 0.0f) r += two;
    return r < two ? r : 0.0f; // a tiny negative value can round up to exactly two links
}

void __fastcall Detour_Advance(uint8_t* track, float dt) {
    reinterpret_cast<AdvanceFn>(g_hook.trampoline)(track, dt);
    if (!coop::LockstepManager::instance().is_lockstep_active()) return;
    auto* rolled = reinterpret_cast<float*>(track + OFFSET);
    *rolled = in_range(*rolled, *reinterpret_cast<const float*>(track + PITCH));
}

} // namespace

bool install(uintptr_t adv_physic) {
    if (g_hook.installed) return true;
    if (!adv_physic) return false;
    auto* target = reinterpret_cast<uint8_t*>(adv_physic + RVA_ADVANCE);
    if (memcmp(target, EXPECT, sizeof EXPECT) != 0) {
        LOG_WARN("Track belts: unexpected code in adv_physic, broken tracks may differ between PCs");
        return false;
    }
    const bool ok = hook::install_inline(g_hook, target, reinterpret_cast<void*>(&Detour_Advance), sizeof EXPECT);
    LOG_INFO("Track belts ignore the local screen in co-op: %s", ok ? "on" : "FAILED");
    return ok;
}

void remove() {
    if (g_hook.installed) hook::remove_inline(g_hook);
}

} // namespace gtmf::track_belt
