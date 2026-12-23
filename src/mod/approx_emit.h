#pragma once
// Builds the replacement code for one group of moved instructions. Header-only so tests/ can run it outside the game.
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace gtmf::approx_math {

struct Chunk {
    uint32_t rva;
    uint8_t  len;       // bytes moved out of the engine code (whole instructions, >= 5)
    uint8_t  at[2];     // offsets of the approximate instructions, 255 = none
    uint8_t  size[2];
    uint8_t  rip[2];    // offsets of rip-relative disp32 fields, 255 = none
};
struct Module {
    const char*  name;
    const Chunk* chunks;
    uint32_t     count;
    uint32_t     instructions;
    uint32_t     crc;   // of all moved bytes; another game build is left alone
};

constexpr size_t MAX_CODE = 192; // upper bound of the code emitted per chunk

struct Emitter {
    uint8_t* p;
    const uint8_t* ones; // 16-byte aligned {1,1,1,1}
    void b(std::initializer_list<int> v) { for (int x : v) *p++ = static_cast<uint8_t>(x); }
    void rel32(const uint8_t* target) { const int32_t d = static_cast<int32_t>(target - (p + 4)); memcpy(p, &d, 4); p += 4; }

    // One rsqrtss/rsqrtps/rcpss/rcpps -> the exact result in the same register. Flags and all other registers survive.
    bool exact(const uint8_t* in, size_t n, const uint8_t** new_modrm) {
        size_t i = 0;
        const bool ss = in[0] == 0xF3;
        if (ss) ++i;
        uint8_t rex = 0;
        if ((in[i] & 0xF0) == 0x40) rex = in[i++];
        if (in[i] != 0x0F || (in[i + 1] != 0x52 && in[i + 1] != 0x53) || i + 3 > n) return false;
        const bool rsqrt = in[i + 1] == 0x52;
        if (!rsqrt && ss) return false; // rcpss does not occur in the simulation modules
        const int dst = ((in[i + 2] >> 3) & 7) | ((rex & 4) ? 8 : 0);
        const int tmp = dst == 0 ? 1 : 0;
        // sqrtss/sqrtps dst, src   (rcpps: movaps dst, src)
        if (ss) b({0xF3});
        if (rex) b({rex});
        b({0x0F, rsqrt ? 0x51 : 0x28});
        *new_modrm = p;
        memcpy(p, in + i + 2, n - i - 2); p += n - i - 2;
        const int r = (dst & 7), hi = dst >> 3;
        b({0x48, 0x8D, 0x64, 0x24, 0xE0});                              // lea rsp, [rsp-32]
        b({0x0F, 0x11, 0x04 | tmp << 3, 0x24});                         // movups [rsp], tmp
        b({0x0F, 0x28, 0x05 | tmp << 3}); rel32(ones);                  // movaps tmp, [ones]
        if (ss) b({0xF3});
        if (hi) b({0x41});
        b({0x0F, 0x5E, 0xC0 | tmp << 3 | r});                           // divss/divps tmp, dst
        if (ss) b({0xF3});
        if (hi) b({0x44});
        b({0x0F, ss ? 0x10 : 0x28, 0xC0 | r << 3 | tmp});               // movss/movaps dst, tmp
        b({0x0F, 0x10, 0x04 | tmp << 3, 0x24});                         // movups tmp, [rsp]
        b({0x48, 0x8D, 0x64, 0x24, 0x20});                              // lea rsp, [rsp+32]
        return true;
    }

    // Copies the moved instructions of `c` (still at `src`), swapping the approximate ones, and jumps back.
    bool chunk(const Chunk& c, const uint8_t* src) {
        for (size_t o = 0; o < c.len;) {
            int k = -1;
            for (int j = 0; j < 2; ++j) if (c.at[j] == o) k = j;
            if (k >= 0) {
                const uint8_t* m = nullptr;
                const size_t n = c.size[k];
                if (!exact(src + o, n, &m)) return false;
                const size_t end = o + n;
                for (uint8_t r : c.rip) if (r != 255 && r >= o && r < end) fix(const_cast<uint8_t*>(m) + 1, src + r);
                o += n;
                continue;
            }
            *p = src[o];
            for (uint8_t r : c.rip) if (r == o) { fix(p, src + r); p += 3; o += 3; break; }
            ++p; ++o;
        }
        b({0xE9}); rel32(src + c.len);
        return true;
    }

private:
    // Same absolute target from the new place. (Any trailing immediate shifts both sides equally.)
    static void fix(uint8_t* at, const uint8_t* from) {
        int32_t d; memcpy(&d, from, 4);
        d = static_cast<int32_t>(d + (from - at));
        memcpy(at, &d, 4);
    }
};

} // namespace gtmf::approx_math
