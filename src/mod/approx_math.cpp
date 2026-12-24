#include "approx_math.h"
#include "approx_emit.h"
#include "../common/log.h"
#include <windows.h>
#include <vector>

namespace gtmf::approx_math {
namespace {
#include "approx_sites.inc"

struct Applied { uint8_t* base; const Module* mod; std::vector<uint8_t> saved; };
std::vector<Applied> g_applied;

uint32_t crc32(uint32_t crc, const uint8_t* p, size_t n) {
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

} // namespace

// rel32 jumps need the new code within 2 GB of the module.
uint8_t* alloc_near(uint8_t* base, size_t size) {
    const uintptr_t at = reinterpret_cast<uintptr_t>(base);
    const uintptr_t lo = at > 0x60000000u ? at - 0x60000000u : 0x10000u, hi = at + 0x60000000u;
    MEMORY_BASIC_INFORMATION mi{};
    for (uintptr_t a = at; a < hi && VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof(mi));) {
        const uintptr_t start = (reinterpret_cast<uintptr_t>(mi.BaseAddress) + 0xFFFF) & ~uintptr_t{0xFFFF};
        const uintptr_t end = reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize;
        if (mi.State == MEM_FREE && start + size <= end)
            if (void* p = VirtualAlloc(reinterpret_cast<void*>(start), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
                return static_cast<uint8_t*>(p);
        a = end;
    }
    for (uintptr_t a = at; a > lo && VirtualQuery(reinterpret_cast<void*>(a - 1), &mi, sizeof(mi));) {
        const uintptr_t begin = reinterpret_cast<uintptr_t>(mi.BaseAddress);
        const uintptr_t end = begin + mi.RegionSize;
        if (mi.State == MEM_FREE && mi.RegionSize >= size + 0x10000) {
            const uintptr_t start = (end - size) & ~uintptr_t{0xFFFF};
            if (start >= begin)
                if (void* p = VirtualAlloc(reinterpret_cast<void*>(start), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
                    return static_cast<uint8_t*>(p);
        }
        a = begin;
    }
    return nullptr;
}

namespace {
template <class F> bool with_writable(uint8_t* p, size_t n, F f) {
    DWORD old = 0;
    if (!VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    f();
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    return true;
}

void apply_module(const Module& m) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleA(m.name));
    if (!base) return;
    for (auto& a : g_applied) if (a.mod == &m && a.base == base) return;

    uint32_t crc = 0;
    Applied done{base, &m, {}};
    for (uint32_t i = 0; i < m.count; ++i) {
        const Chunk& c = m.chunks[i];
        crc = crc32(crc, base + c.rva, c.len);
        done.saved.insert(done.saved.end(), base + c.rva, base + c.rva + c.len);
    }
    if (crc != m.crc) {
        LOG_WARN("Exact maths: %s is a different build (crc %08X), left alone. PCs with different CPUs may desync!", m.name, crc);
        g_applied.push_back({base, &m, {}}); // do not try again
        return;
    }
    uint8_t* code = alloc_near(base, 16 + m.count * MAX_CODE);
    if (!code) { LOG_WARN("Exact maths: no memory near %s", m.name); return; }
    const float ones[4] = {1, 1, 1, 1};
    memcpy(code, ones, 16);
    Emitter e{code + 16, code};
    std::vector<uint8_t*> entry;
    for (uint32_t i = 0; i < m.count; ++i) { // build everything first, so a surprise leaves the engine untouched
        entry.push_back(e.p);
        if (!e.chunk(m.chunks[i], base + m.chunks[i].rva)) { LOG_WARN("Exact maths: unexpected code at %s+0x%X", m.name, m.chunks[i].rva); return; }
    }
    FlushInstructionCache(GetCurrentProcess(), code, e.p - code);
    uint32_t n = 0;
    for (uint32_t i = 0; i < m.count; ++i) {
        const Chunk& c = m.chunks[i];
        uint8_t* at = base + c.rva;
        n += with_writable(at, c.len, [&] {
            Emitter j{at, code};
            j.b({0xE9}); j.rel32(entry[i]);
            memset(at + 5, 0x90, c.len - 5u);
        });
    }
    g_applied.push_back(std::move(done));
    LOG_INFO("Exact maths: %s, %u CPU-dependent instructions replaced (%u/%u places)", m.name, m.instructions, n, m.count);
}
} // namespace

void apply() { for (const Module& m : k_modules) apply_module(m); }

void remove() {
    for (auto& a : g_applied) {
        const uint8_t* s = a.saved.data();
        for (uint32_t i = 0; i < a.mod->count && !a.saved.empty(); ++i) {
            const Chunk& c = a.mod->chunks[i];
            with_writable(a.base + c.rva, c.len, [&] { memcpy(a.base + c.rva, s, c.len); });
            s += c.len;
        }
    }
    g_applied.clear(); // the replacement code itself stays: a thread could still be inside it
}
} // namespace gtmf::approx_math
