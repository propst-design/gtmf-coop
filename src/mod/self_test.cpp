#ifdef GTMF_COOP_SELFTEST
#include "self_test.h"
#include "engine_hooks.h"
#include "lockstep.h"
#include "../common/log.h"
#include <windows.h>
#include <cstdlib>
#include <cstring>

namespace gtmf::self_test {
namespace {

int env_int(const char* name, int fallback) {
    char b[32] = {};
    return GetEnvironmentVariableA(name, b, sizeof b) ? atoi(b) : fallback;
}

// Orders one of "this player's" squads somewhere else, through the function the mouse uses. Every second order has options.
int order_one(void* intereff, uint32_t k, uint32_t role, IssueOrderFn issue) {
    __try {
        void* divs = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + 0x290);
        auto vt = *reinterpret_cast<void***>(divs);
        const uintptr_t list = reinterpret_cast<uintptr_t(__fastcall*)(void*)>(vt[0x88 / 8])(divs);
        const uint32_t cnt = *reinterpret_cast<uint32_t*>(list + 0x0C);
        if (!cnt) return -1;
        const uint32_t h = (*reinterpret_cast<const uint32_t**>(list))[((k * 2 + role) * 7) % cnt];
        const uintptr_t u = reinterpret_cast<uintptr_t(__fastcall*)(void*, uint32_t)>(vt[0x58 / 8])(divs, h);
        if (!u) return -2;
        void* men = reinterpret_cast<void*(__fastcall*)(void*, uint32_t, uint32_t, uint32_t)>(vt[0x60 / 8])(divs, h, 1, *reinterpret_cast<uint32_t*>(u + 0x60));
        if (!men || !*reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(men) + 0x0C)) return -3;
        void* first = (*reinterpret_cast<void***>(men))[0];
        const float* p = reinterpret_cast<const float*(__fastcall*)(void*)>((*reinterpret_cast<void***>(first))[0x58 / 8])(first);
        uint8_t ord[0x30] = {};
        auto* f = reinterpret_cast<float*>(ord);
        f[0] = p[0] + static_cast<float>(static_cast<int>(k * 53 % 161) - 80);
        f[2] = p[2] + static_cast<float>(static_cast<int>(k * 97 % 161) - 80);
        f[4] = 1.0f;
        *reinterpret_cast<uint32_t*>(ord + 0x28) = k % 3 == 2 ? 1u : 0u;
        uint32_t options[8] = { k / 2 % 3, 0, 1, 1, 0 };
        return issue(intereff, 1, ord, men, k % 2 ? options : nullptr, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -9; }
}

bool flip_bit(void* objman) {
    __try { // the first random generator in the engine's registry
        const uintptr_t head = *reinterpret_cast<uintptr_t*>(reinterpret_cast<uintptr_t>(objman) + 0x2598);
        const uintptr_t root = *reinterpret_cast<uintptr_t*>(head + 0x08);
        auto* state = *reinterpret_cast<uint32_t**>(root + 0x20);
        if (*reinterpret_cast<uint8_t*>(root + 0x19) || !state) return false;
        *state ^= 1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

} // namespace

bool off(const char* safeguard) {
    char b[256] = {};
    if (!GetEnvironmentVariableA("GTMF_TEST_OFF", b, sizeof b)) return false;
    char* ctx = nullptr;
    for (char* t = strtok_s(b, ",", &ctx); t; t = strtok_s(nullptr, ",", &ctx)) if (!strcmp(t, safeguard)) return true;
    return false;
}

float camera_offset() {
    static const float f = static_cast<float>(env_int("GTMF_TEST_FAR", 0));
    return f;
}

void poll(int slot, bool is_tacgame) {
    static const int ready_s = env_int("GTMF_TEST_READY", 0), pause_s = env_int("GTMF_TEST_PAUSE", 0);
    static ULONGLONG t0 = 0, battle0 = 0, last_pause = 0, last_speed = 0;
    static bool ready = false, pausing = false;
    static uint32_t step = 0;
    auto& ls = coop::LockstepManager::instance();
    if (!ready_s || !is_tacgame || !ls.is_lockstep_active()) return;
    const ULONGLONG now = GetTickCount64();
    if (!t0) t0 = now;
    if (!ready && now - t0 > ready_s * 1000ull) { ready = true; LOG_INFO("SELF-TEST: deploy ready"); ls.request_deploy_ready(); }
    if (!engine::is_battle_phase_started()) return;
    if (!battle0) { battle0 = last_pause = now; }
    char sp[16] = {};
    GetEnvironmentVariableA("GTMF_TEST_SPEED", sp, sizeof sp);
    const bool cycle = !strcmp(sp, "cycle");
    if (sp[0] && slot == static_cast<int>(step % 2) && (!last_speed || (cycle && now - last_speed > 14000))) { // the players take turns
        static const uint16_t speeds[] = { 100, 400, 200, 50, 400 };
        const uint16_t v = cycle ? speeds[step / 2 % 5] : static_cast<uint16_t>(atoi(sp));
        LOG_INFO("SELF-TEST: speed %u%%", v);
        ls.request_speed_set(v);
        last_speed = now;
        if (cycle) step += 2;
    } else if (sp[0] && !last_speed && slot == 1) { last_speed = now; step = 1; }
    if (pause_s && now - last_pause > (pausing ? 2500ull : pause_s * 1000ull + slot * 3700ull)) {
        pausing = !pausing;
        last_pause = now;
        LOG_INFO("SELF-TEST: pause key");
        ls.request_pause_toggle();
    }
}

void before_step(void* objman, uint32_t turn) {
    static const int at = env_int("GTMF_TEST_BREAK", -1);
    if (at >= 0 && turn == static_cast<uint32_t>(at)) LOG_WARN("SELF-TEST: flipped one bit of the simulation: %s", flip_bit(objman) ? "yes" : "FAILED");
}

void show_smoke_kinds(const uint8_t* kinds, uint32_t count, size_t stride, size_t fourcc, size_t limit) {
    static uint32_t seen = 0;
    if (count == seen) return;
    seen = count;
    uint32_t smoke = 0, readable = 0;
    for (uint32_t i = 0; i < count; ++i, kinds += stride) {
        const uint8_t* t = kinds + fourcc;
        if (t[0] >= 'A' && t[0] <= 'Z' && t[1] >= '0' && t[1] <= 'Z') ++readable;
        if (memcmp(t, "CSR", 3) == 0 || memcmp(t, "SCR", 3) == 0) { ++smoke; LOG_INFO("SELF-TEST: smoke kind %u '%.4s' limit %.1f m", i, t, *reinterpret_cast<const float*>(kinds + limit)); }
    }
    LOG_INFO("SELF-TEST: smoke table has %u kinds, %u with a readable type, %u block sight", count, readable, smoke);
}

void give_orders(void* intereff, IssueOrderFn issue, bool started) {
    static const int every = env_int("GTMF_TEST_ORDERS", 0);
    static ULONGLONG next = 0;
    static uint32_t k = 0;
    auto& ls = coop::LockstepManager::instance();
    if (!every || !started || !ls.is_lockstep_active() || GetTickCount64() < next) return;
    next = GetTickCount64() + every;
    const int r = order_one(intereff, k++, ls.is_host() ? 0 : 1, issue);
    LOG_INFO("SELF-TEST: order %u -> %d", k, r);
}

} // namespace gtmf::self_test
#endif
