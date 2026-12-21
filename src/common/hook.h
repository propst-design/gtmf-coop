#pragma once
#include <cstdint>
#include <cstddef>

namespace gtmf::hook {

struct InlineHook {
    void*    target = nullptr;
    void*    trampoline = nullptr;
    uint8_t  orig_bytes[32] = {};
    size_t   stolen_len = 0;
    bool     installed = false;
};

// Installs a 14-byte x64 absolute detour (FF 25 00 00 00 00 <addr64>) at `target`.
// `stolen_len` MUST be >= 14 and end on an exact instruction boundary with NO RIP-relative
// instructions inside the stolen prologue (we verified every hooked prologue via dumpbin!).
bool install_inline(InlineHook& h, void* target, void* detour, size_t stolen_len);
void remove_inline(InlineHook& h);

// Safe virtual table slot swapper (no instruction patching required).
bool swap_vtable_slot(void* obj_or_vtable, size_t byte_offset, void* detour, void** orig_out, bool is_vtable_ptr = false);

} // namespace gtmf::hook
