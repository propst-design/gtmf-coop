#include "aircraft_order.h"
#include "approx_math.h"
#include "../common/log.h"
#include <windows.h>
#include <cstring>

namespace gtmf::aircraft_order {
namespace {

// Each: cmp rbx, rax / jbe +n. rbx is this aircraft and rax the other one, already checked for null.
constexpr uint32_t SITES[] = { 0x1606D5, 0x1607E8, 0x1609FC, 0x160A5A, 0x160AB6,
                               0x160B1B, 0x160B83, 0x160BEB, 0x160C53, 0x160CBB };
constexpr uint8_t  EXPECT[4] = { 0x48,0x3B,0xD8, 0x76 };
constexpr size_t   LEN = 5, STUB = 32;
constexpr uint8_t  UNIT_ID = 0x70;

uint8_t* g_base = nullptr;
uint8_t  g_saved[_countof(SITES)][LEN];

void put_rel32(uint8_t* at, const uint8_t* target) {
    const auto d = static_cast<int32_t>(target - (at + 4));
    memcpy(at, &d, 4);
}

bool write_code(uint8_t* at, const uint8_t (&code)[LEN]) {
    DWORD old = 0;
    if (!VirtualProtect(at, LEN, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(at, code, LEN);
    VirtualProtect(at, LEN, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, LEN);
    return true;
}

} // namespace

bool install(uintptr_t adv_physic) {
    if (g_base) return true;
    auto* base = reinterpret_cast<uint8_t*>(adv_physic);
    if (!base) return false;
    for (uint32_t rva : SITES)
        if (memcmp(base + rva, EXPECT, sizeof EXPECT) != 0) {
            LOG_WARN("Aircraft order: unexpected code at adv_physic+0x%X, left alone", rva);
            return false;
        }
    uint8_t* stub = approx_math::alloc_near(base, _countof(SITES) * STUB);
    if (!stub) { LOG_WARN("Aircraft order: no memory near adv_physic"); return false; }

    bool ok = true;
    for (size_t i = 0; i < _countof(SITES); ++i, stub += STUB) {
        uint8_t* at = base + SITES[i];
        const uint8_t* next = at + LEN;
        const uint8_t head[] = { 0x52,                   // push rdx
                                 0x8B,0x53,UNIT_ID,      // mov  edx, [rbx+70h]
                                 0x3B,0x50,UNIT_ID,      // cmp  edx, [rax+70h]
                                 0x5A,                   // pop  rdx (keeps the flags)
                                 0x0F,0x86,0,0,0,0,      // jbe  where the original went
                                 0xE9,0,0,0,0 };         // jmp  back
        memcpy(stub, head, sizeof head);
        put_rel32(stub + 10, next + static_cast<int8_t>(at[4]));
        put_rel32(stub + 15, next);
        uint8_t jump[LEN] = { 0xE9 };
        const auto d = static_cast<int32_t>(stub - next);
        memcpy(jump + 1, &d, 4);
        memcpy(g_saved[i], at, LEN);
        FlushInstructionCache(GetCurrentProcess(), stub, STUB);
        ok &= write_code(at, jump);
    }
    g_base = base;
    LOG_INFO("Aircraft avoid each other by unit id in co-op: %s", ok ? "on" : "INCOMPLETE");
    return ok;
}

void remove() {
    if (!g_base) return;
    for (size_t i = 0; i < _countof(SITES); ++i) write_code(g_base + SITES[i], g_saved[i]);
    g_base = nullptr; // the stubs stay: a thread could still be inside one
}

} // namespace gtmf::aircraft_order
