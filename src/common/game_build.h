#pragma once
// Identifies the game build whose addresses and struct offsets this mod was written for.
// Every hook target is a fixed RVA, so on any other build (older or newer) patching would
// overwrite the middle of unrelated functions. Check this BEFORE installing any hook.
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace gtmf::game_build {

struct ModuleStamp {
    const char* name;
    uint32_t    stamp; // IMAGE_FILE_HEADER::TimeDateStamp
};

// GRAVITECH3 6.02, Build Dec 18 2026 16:03:54. Update together with the RVAs.
inline constexpr const char* kSupportedBuild = "6.02 (Dec 18 2026)";
inline constexpr ModuleStamp kSupported[] = {
    {"base_shell.codelib",   0x6B253D6F},
    {"base_main.codelib",    0x6B253D4B},
    {"basic_render.codelib", 0x6B253D30},
    {"basic_game.codelib",   0x6B253E06},
    {"adv_render.codelib",   0x6B253D48},
    {"adv_game.codelib",     0x6B253E19},
    {"adv_opgame.codelib",   0x6B253DF7},
    {"adv_qbattle.codelib",  0x6B253DC6},
};

// Returns 0 if `image` does not start with a PE header.
inline uint32_t pe_stamp(const void* image) {
    if (!image) return 0;
    auto* base = static_cast<const uint8_t*>(image);
    IMAGE_DOS_HEADER dos;
    memcpy(&dos, base, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew > 0x1000) return 0;
    IMAGE_NT_HEADERS64 nt;
    memcpy(&nt, base + dos.e_lfanew, sizeof(nt));
    return nt.Signature == IMAGE_NT_SIGNATURE ? nt.FileHeader.TimeDateStamp : 0;
}

struct Result {
    bool        ok = false;
    const char* module = "base_main.codelib"; // first module that did not match
    uint32_t    found = 0;                    // 0 = not loaded / unreadable
};

// `find_module(name)` returns the image base or nullptr. Modules that are not loaded are
// skipped (menu and battle load different sets), except base_main, which is always present.
template <class FindModule>
Result check(FindModule find_module) {
    Result r;
    bool have_main = false;
    for (const auto& m : kSupported) {
        const void* image = find_module(m.name);
        if (!image) continue;
        const uint32_t found = pe_stamp(image);
        if (found != m.stamp) {
            r.module = m.name;
            r.found = found;
            return r;
        }
        if (strcmp(m.name, "base_main.codelib") == 0) have_main = true;
    }
    r.ok = have_main;
    return r;
}

inline Result check_loaded() {
    return check([](const char* n) { return static_cast<const void*>(GetModuleHandleA(n)); });
}

} // namespace gtmf::game_build
