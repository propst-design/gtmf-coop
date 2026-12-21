#include "hook.h"
#include "log.h"
#include <windows.h>
#include <cstring>

namespace gtmf::hook {

static void write_abs_jmp14(uint8_t* dst, void* target_addr) {
    // jmp qword ptr [rip+0] ; dq target_addr
    dst[0] = 0xFF;
    dst[1] = 0x25;
    dst[2] = 0x00;
    dst[3] = 0x00;
    dst[4] = 0x00;
    dst[5] = 0x00;
    uint64_t addr = reinterpret_cast<uint64_t>(target_addr);
    memcpy(dst + 6, &addr, 8);
}

bool install_inline(InlineHook& h, void* target, void* detour, size_t stolen_len) {
    if (h.installed) return true;
    if (!target || !detour || stolen_len < 14 || stolen_len > sizeof(h.orig_bytes)) {
        LOG_ERROR("install_inline: invalid args target=%p detour=%p len=%zu", target, detour, stolen_len);
        return false;
    }

    // Allocate executable trampoline (stolen_len + 14 bytes jmp back)
    uint8_t* tramp = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) {
        LOG_ERROR("install_inline: VirtualAlloc failed (%lu)", GetLastError());
        return false;
    }

    memcpy(h.orig_bytes, target, stolen_len);
    memcpy(tramp, target, stolen_len);
    write_abs_jmp14(tramp + stolen_len, static_cast<uint8_t*>(target) + stolen_len);
    FlushInstructionCache(GetCurrentProcess(), tramp, 64);

    DWORD old_prot = 0;
    if (!VirtualProtect(target, stolen_len, PAGE_EXECUTE_READWRITE, &old_prot)) {
        LOG_ERROR("install_inline: VirtualProtect failed (%lu)", GetLastError());
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    write_abs_jmp14(static_cast<uint8_t*>(target), detour);
    for (size_t i = 14; i < stolen_len; ++i) {
        static_cast<uint8_t*>(target)[i] = 0x90; // NOP pad
    }

    DWORD dummy = 0;
    VirtualProtect(target, stolen_len, old_prot, &dummy);
    FlushInstructionCache(GetCurrentProcess(), target, stolen_len);

    h.target = target;
    h.trampoline = tramp;
    h.stolen_len = stolen_len;
    h.installed = true;
    return true;
}

void remove_inline(InlineHook& h) {
    if (!h.installed || !h.target) return;
    DWORD old_prot = 0;
    if (VirtualProtect(h.target, h.stolen_len, PAGE_EXECUTE_READWRITE, &old_prot)) {
        memcpy(h.target, h.orig_bytes, h.stolen_len);
        DWORD dummy = 0;
        VirtualProtect(h.target, h.stolen_len, old_prot, &dummy);
        FlushInstructionCache(GetCurrentProcess(), h.target, h.stolen_len);
    }
    if (h.trampoline) {
        VirtualFree(h.trampoline, 0, MEM_RELEASE);
        h.trampoline = nullptr;
    }
    h.installed = false;
}

bool swap_vtable_slot(void* obj_or_vtable, size_t byte_offset, void* detour, void** orig_out, bool is_vtable_ptr) {
    if (!obj_or_vtable || !detour) return false;
    uint8_t* vtable = is_vtable_ptr
        ? static_cast<uint8_t*>(obj_or_vtable)
        : *reinterpret_cast<uint8_t**>(obj_or_vtable);
    if (!vtable) return false;

    void** slot = reinterpret_cast<void**>(vtable + byte_offset);
    if (*slot == detour) return true;

    DWORD old_prot = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_prot)) {
        LOG_ERROR("swap_vtable_slot: VirtualProtect failed at %p (%lu)", slot, GetLastError());
        return false;
    }
    if (orig_out && !*orig_out) {
        *orig_out = *slot;
    }
    *slot = detour;
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), old_prot, &dummy);
    return true;
}

} // namespace gtmf::hook
