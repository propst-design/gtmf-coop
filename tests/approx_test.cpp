// Runs the emitted replacement code for every register/operand form the engine uses and compares it with plain IEEE maths.
#include "../src/mod/approx_emit.h"
#include <windows.h>
#include <xmmintrin.h>
#include <cmath>
#include <cstdio>
using namespace gtmf::approx_math;

struct alignas(16) Regs { float x[16][4]; };
static uint8_t* g_mem;
static int fails = 0;

// void run(Regs*): loads xmm0-15, executes `body` at a fixed place, stores xmm0-15.
static void build_and_run(const uint8_t* body, const Chunk& c, Regs& r) {
    uint8_t* site = g_mem + 0x1000;
    memcpy(site, body, c.len);
    float one[4] = {1, 1, 1, 1}; memcpy(g_mem, one, 16);
    Emitter e{g_mem + 0x100, g_mem};
    if (!e.chunk(c, site)) { ++fails; printf("emit refused\n"); return; }
    if (e.p - (g_mem + 0x100) > (ptrdiff_t)MAX_CODE) { ++fails; printf("code too long\n"); }
    Emitter w{site, g_mem}; w.b({0xE9}); w.rel32(g_mem + 0x100);
    memset(site + 5, 0xCC, c.len - 5u);
    uint8_t* q = g_mem + 0x2000; uint8_t* f = q;
    auto put = [&](std::initializer_list<int> v) { for (int x : v) *q++ = (uint8_t)x; };
    put({0x51, 0x48, 0x81, 0xEC, 0xA0, 0, 0, 0});                                  // push rcx; sub rsp,160
    for (int i = 6; i < 16; ++i) { if (i > 7) put({0x44}); put({0x0F, 0x11, 0x84 | (i & 7) << 3, 0x24, (i - 6) * 16, 0, 0, 0}); }
    for (int i = 0; i < 16; ++i) { if (i > 7) put({0x44}); put({0x0F, 0x10, 0x81 | (i & 7) << 3, i * 16, 0, 0, 0}); }
    put({0xE9}); { int32_t d = (int32_t)(site - (q + 4)); memcpy(q, &d, 4); q += 4; }
    uint8_t* back = site + c.len;
    Emitter k{back, g_mem}; k.b({0xE9}); k.rel32(q);
    put({0x48, 0x8B, 0x8C, 0x24, 0xA0, 0, 0, 0});                                  // mov rcx,[rsp+160]
    for (int i = 0; i < 16; ++i) { if (i > 7) put({0x44}); put({0x0F, 0x11, 0x81 | (i & 7) << 3, i * 16, 0, 0, 0}); }
    for (int i = 6; i < 16; ++i) { if (i > 7) put({0x44}); put({0x0F, 0x10, 0x84 | (i & 7) << 3, 0x24, (i - 6) * 16, 0, 0, 0}); }
    put({0x48, 0x81, 0xC4, 0xA0, 0, 0, 0, 0x59, 0xC3});
    FlushInstructionCache(GetCurrentProcess(), g_mem, 0x3000);
    reinterpret_cast<void (*)(Regs*)>(f)(&r);
}

static bool same(float a, float b) { return memcmp(&a, &b, 4) == 0 || (a != a && b != b); }

int main() {
    g_mem = (uint8_t*)VirtualAlloc(nullptr, 0x3000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    _mm_setcsr(0x9FC0);
    int cases = 0;
    const float in[] = {1.0f, 2.0f, 1e-12f, 3.3e7f, 0.0f, 0.37f, INFINITY, 123.456f};
    for (int op = 0; op < 3; ++op) for (int d = 0; d < 16; ++d) for (int s = 0; s <= 16; ++s) for (float v : in) {
        // op 0 rsqrtss, 1 rsqrtps, 2 rcpps; s == 16 is a rip-relative operand. Followed by addps xmm(d^1), xmm(d) as a moved neighbour.
        uint8_t b[40]; size_t n = 0;
        if (op == 0) b[n++] = 0xF3;
        const int rex = 0x40 | (d > 7 ? 4 : 0) | (s < 16 && s > 7 ? 1 : 0);
        if (rex != 0x40) b[n++] = (uint8_t)rex;
        b[n++] = 0x0F; b[n++] = op == 2 ? 0x53 : 0x52;
        Chunk c{0, 0, {0, 255}, {0, 0}, {255, 255}};
        if (s < 16) b[n++] = (uint8_t)(0xC0 | (d & 7) << 3 | (s & 7));
        else { b[n++] = (uint8_t)(0x05 | (d & 7) << 3); c.rip[0] = (uint8_t)n; int32_t rel = (int32_t)(0x40 - (0x1000 + n + 4)); memcpy(b + n, &rel, 4); n += 4; }
        c.size[0] = (uint8_t)n;
        const int o = d ^ 1;
        if (d > 7) b[n++] = 0x45;
        b[n++] = 0x0F; b[n++] = 0x58; b[n++] = (uint8_t)(0xC0 | (o & 7) << 3 | (d & 7));
        c.len = (uint8_t)n;
        Regs r, w;
        for (int i = 0; i < 16; ++i) for (int l = 0; l < 4; ++l) r.x[i][l] = 0.5f + i * 3 + l;
        float src[4] = {v, v * 0.5f + 1, 7, 9};
        if (s < 16) memcpy(r.x[s], src, 16); else memcpy(g_mem + 0x40, src, 16);
        w = r;
        for (int l = 0; l < (op == 0 ? 1 : 4); ++l) { volatile float t = src[l]; if (op < 2) { t = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(t))); } w.x[d][l] = 1.0f / t; }
        for (int l = 0; l < 4; ++l) w.x[o][l] += w.x[d][l];
        build_and_run(b, c, r); ++cases;
        for (int i = 0; i < 16; ++i) for (int l = 0; l < 4; ++l) if (!same(r.x[i][l], w.x[i][l])) { if (fails++ < 8) printf("op %d d %d s %d v %g: xmm%d[%d] %g want %g\n", op, d, s, v, i, l, r.x[i][l], w.x[i][l]); }
    }
    printf("approx_test: %d cases, %d mismatches\n", cases, fails);
    return fails ? 1 : 0;
}
