#include "smoke_sync.h"
#include "engine_hooks.h"
#include "lockstep.h"
#include "self_test.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <cstring>

namespace gtmf::smoke_sync {
namespace {

constexpr uintptr_t RVA_SPAWN  = 0x4C430; // i_partsys: create N particles for one emitter
constexpr uintptr_t RVA_UPDATE = 0x340C0; // i_partsys: once per simulation step
constexpr uint32_t  OFF_RANDOM = 0x290;   // the random stream all particles share
constexpr uint32_t  OFF_KINDS = 0x308, OFF_KIND_COUNT = 0x314, KIND_STRIDE = 0x210;
constexpr uint32_t  KIND_FOURCC = 0xC0, KIND_CAMERA_LIMIT = 0x1B0;
constexpr uint32_t  EFFECT_FOURCC = 0x08;
constexpr uint32_t  EMITTER_POS = 0x30, EMITTER_AGE = 0x84;
constexpr uint32_t  SCR = 0x00524353, SCR2 = 0x32524353; // 'SCR', 'SCR2': the only particles that block sight

hook::InlineHook g_spawn, g_update;

bool lockstep() { return coop::LockstepManager::instance().is_lockstep_active(); }

uint32_t mix(uint32_t h, const void* data, size_t n) {
    const auto* b = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 16777619u;
    return h;
}

// The same on both PCs whatever order the emitters run in. Returns false for particles that don't block sight.
bool seed_for(const uint8_t* emitter, const uint8_t* effect, const float* pos, uint32_t count, uint32_t& seed) {
    __try {
        const uint32_t type = *reinterpret_cast<const uint32_t*>(effect + EFFECT_FOURCC);
        if (type != SCR && type != SCR2) return false;
        uint32_t h = mix(2166136261u, &type, 4);
        h = mix(h, emitter + EMITTER_POS, 12);
        h = mix(h, emitter + EMITTER_AGE, 4);
        h = mix(h, pos, 12);
        h = mix(h, &count, 4);
        seed = h;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void __fastcall Detour_Spawn(uint8_t* parts, uint8_t* emitter, uint8_t* effect, const float* pos, uint32_t count,
                             uint32_t first, uint32_t emitter_index, void* path, float scale) {
    auto orig = reinterpret_cast<decltype(&Detour_Spawn)>(g_spawn.trampoline);
    uint32_t seed = 0;
    if (!lockstep() || !seed_for(emitter, effect, pos, count, seed)) {
        orig(parts, emitter, effect, pos, count, first, emitter_index, path, scale);
        return;
    }
    auto* random = reinterpret_cast<uint32_t*>(parts + OFF_RANDOM);
    const uint32_t shared = *random;
    *random = seed;
    orig(parts, emitter, effect, pos, count, first, emitter_index, path, scale);
    *random = shared;
}

// The engine also skips new puffs when the local camera is farther away than this limit (0 = no limit).
void drop_camera_limit(uint8_t* parts) {
    __try {
        uint8_t* k = *reinterpret_cast<uint8_t**>(parts + OFF_KINDS);
        const uint32_t n = *reinterpret_cast<uint32_t*>(parts + OFF_KIND_COUNT);
        if (!k || n > 4096) return;
        SELF_TEST(show_smoke_kinds(k, n, KIND_STRIDE, KIND_FOURCC, KIND_CAMERA_LIMIT));
        for (uint32_t i = 0; i < n; ++i, k += KIND_STRIDE) {
            const uint32_t type = *reinterpret_cast<uint32_t*>(k + KIND_FOURCC);
            float& limit = *reinterpret_cast<float*>(k + KIND_CAMERA_LIMIT);
            if ((type != SCR && type != SCR2) || limit <= 0.0f) continue;
            LOG_INFO("Smoke that blocks sight: ignoring its %.0f m camera limit in co-op (kind %u)", limit, i);
            limit = 0.0f; // the table is reloaded with every battle
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void __fastcall Detour_Update(uint8_t* parts, float dt) {
    if (parts && lockstep()) drop_camera_limit(parts);
    reinterpret_cast<decltype(&Detour_Update)>(g_update.trampoline)(parts, dt);
}

bool hook_at(hook::InlineHook& h, uintptr_t base, uintptr_t rva, void* detour, const uint8_t (&expect)[8], size_t len) {
    void* at = reinterpret_cast<void*>(base + rva);
    if (memcmp(at, expect, sizeof expect) != 0) {
        LOG_WARN("Smoke sync: unexpected code at adv_render+0x%llX", static_cast<unsigned long long>(rva));
        return false;
    }
    return hook::install_inline(h, at, detour, len);
}

} // namespace

bool install(uintptr_t base) {
    if (!base) return false;
    if (g_spawn.installed) return true;
    bool ok = hook_at(g_spawn, base, RVA_SPAWN, reinterpret_cast<void*>(&Detour_Spawn),
                      { 0x48,0x8B,0xC4,0x48,0x89,0x58,0x10,0x4C }, 15);
    ok &= hook_at(g_update, base, RVA_UPDATE, reinterpret_cast<void*>(&Detour_Update),
                  { 0x48,0x89,0x5C,0x24,0x18,0x56,0x57,0x41 }, 18);
    LOG_INFO("Smoke that blocks sight is the same on both PCs: %s", ok ? "on" : "INCOMPLETE");
    return ok;
}

void remove() {
    for (auto* h : { &g_spawn, &g_update })
        if (h->installed) hook::remove_inline(*h);
}

} // namespace gtmf::smoke_sync
