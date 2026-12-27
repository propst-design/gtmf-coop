#include "order_defaults.h"
#include "approx_math.h"
#include "../common/log.h"
#include <windows.h>
#include <cstring>

namespace gtmf::order_defaults {
namespace {

// IssueOrder, adv_game+0x17B8A0: test rax, rax / je +0Dh / movups xmm0, [rax] ... copies 20 bytes of options.
constexpr uint32_t SITE = 0x17C1A7;
constexpr uint8_t  EXPECT[] = { 0x48,0x85,0xC0, 0x74,0x0D, 0x0F,0x10,0x00, 0x0F,0x11,0x46,0x30, 0x8B,0x40,0x10, 0x89,0x46,0x40 };
constexpr uint32_t DEFAULTS[5] = { 0, 0, 1, 1, 0 }; // what the game's replay code starts from, adv_interf+0x15131
constexpr size_t   LEN = 5, DATA = 32;

uint8_t* g_at = nullptr;

bool write_code(uint8_t* at, const uint8_t* code) {
    DWORD old = 0;
    if (!VirtualProtect(at, LEN, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(at, code, LEN);
    VirtualProtect(at, LEN, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, LEN);
    return true;
}

} // namespace

bool install(uintptr_t adv_game) {
    if (g_at) return true;
    if (!adv_game) return false;
    auto* at = reinterpret_cast<uint8_t*>(adv_game + SITE);
    if (memcmp(at, EXPECT, sizeof EXPECT) != 0) {
        LOG_WARN("Order defaults: unexpected code at adv_game+0x%X, left alone", SITE);
        return false;
    }
    uint8_t* stub = approx_math::alloc_near(reinterpret_cast<uint8_t*>(adv_game), DATA + sizeof DEFAULTS);
    if (!stub) { LOG_WARN("Order defaults: no memory near adv_game"); return false; }
    uint8_t code[] = { 0x48,0x85,0xC0,             // test rax, rax
                       0x75,0x07,                  // jne  +7
                       0x48,0x8D,0x05,0,0,0,0,     // lea  rax, [DEFAULTS]
                       0xE9,0,0,0,0 };             // jmp  back to the copy
    const auto data = static_cast<int32_t>(DATA - 12);
    const auto back = static_cast<int32_t>((at + LEN) - (stub + sizeof code));
    memcpy(code + 8, &data, 4);
    memcpy(code + 13, &back, 4);
    memcpy(stub, code, sizeof code);
    memcpy(stub + DATA, DEFAULTS, sizeof DEFAULTS);
    FlushInstructionCache(GetCurrentProcess(), stub, DATA);
    uint8_t jump[LEN] = { 0xE9 };
    const auto d = static_cast<int32_t>(stub - (at + LEN));
    memcpy(jump + 1, &d, 4);
    if (!write_code(at, jump)) return false;
    g_at = at;
    LOG_INFO("Orders without options use the game's defaults in co-op: on");
    return true;
}

void remove() {
    if (!g_at) return;
    write_code(g_at, EXPECT);
    g_at = nullptr; // the stub stays: a thread could still be inside it
}

} // namespace gtmf::order_defaults
