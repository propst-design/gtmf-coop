#include "clean_memory.h"
#include "../common/log.h"
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <malloc.h>

namespace gtmf::clean_memory {
namespace {
constexpr const char* CRT_HEAP = "api-ms-win-crt-heap-l1-1-0.dll";
constexpr const char* MODULES[] = {"adv_physic.codelib", "adv_game.codelib", "basic_physic.codelib", "basic_game.codelib", "base_main.codelib"};
constexpr int COUNT = static_cast<int>(sizeof(MODULES) / sizeof(MODULES[0]));
int g_fill = 0;

using Malloc_t = void*(__cdecl*)(size_t);
using AlignedMalloc_t = void*(__cdecl*)(size_t, size_t);
Malloc_t g_malloc = nullptr;
AlignedMalloc_t g_aligned = nullptr;
struct Slot { void** at; void* old; };
Slot g_slots[COUNT * 2]{};

void* __cdecl clean_malloc(size_t n) {
    void* p = g_malloc(n);
    if (p) memset(p, g_fill, n);
    return p;
}
void* __cdecl clean_aligned(size_t n, size_t a) {
    void* p = g_aligned(n, a);
    if (p) memset(p, g_fill, n);
    return p;
}

void write_slot(void** at, void* value) {
    DWORD prot = 0;
    if (!VirtualProtect(at, sizeof(void*), PAGE_READWRITE, &prot)) return;
    *at = value;
    VirtualProtect(at, sizeof(void*), prot, &prot);
}

void** find_import(HMODULE mod, const char* fn) {
    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (_stricmp(reinterpret_cast<const char*>(base + d->Name), CRT_HEAP) != 0 || !d->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->OriginalFirstThunk);
        auto* funcs = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++funcs) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            auto* by_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(by_name->Name), fn) == 0) return reinterpret_cast<void**>(&funcs->u1.Function);
        }
    }
    return nullptr;
}

template <class F>
bool hook(Slot& s, HMODULE mod, const char* fn, F& orig, void* detour) {
    if (s.at) return false;
    void** at = find_import(mod, fn);
    if (!at) return false;
    if (!orig) orig = reinterpret_cast<F>(*at);
    if (*at != reinterpret_cast<void*>(orig)) return false; // someone else's hook: leave it alone
    s = {at, *at};
    write_slot(at, detour);
    return true;
}
}

void install() {
    int done = 0;
    for (int i = 0; i < COUNT; ++i) {
        HMODULE mod = GetModuleHandleA(MODULES[i]);
        if (!mod) continue;
        done += hook(g_slots[i * 2], mod, "malloc", g_malloc, reinterpret_cast<void*>(&clean_malloc));
        done += hook(g_slots[i * 2 + 1], mod, "_aligned_malloc", g_aligned, reinterpret_cast<void*>(&clean_aligned));
    }
    if (done) LOG_INFO("New battle memory is blanked in co-op: %d allocators hooked", done);
}

void remove() {
    for (Slot& s : g_slots) {
        if (s.at) write_slot(s.at, s.old);
        s = {};
    }
}
}
