#include "place_sync.h"
#include "engine_hooks.h"
#include "lockstep.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <intrin.h>
#include <atomic>
#include <cstring>
#include <vector>

namespace gtmf::place_sync {
namespace {

constexpr uint32_t EVENT_MAGIC = 0x434C5047u; // 'GPLC'
constexpr uint32_t MAX_UNITS = 2048;

enum Op : uint8_t { OP_PLACE = 1, OP_NEAR, OP_REMOVE, OP_MOVE_GROUP, OP_ROTATE_GROUP, OP_FORMATION, OP_SQUAD_FLAGS, OP_FIRE_SECTOR, OP_TURN, OP_MOUNT };

// i_aiplacer vtable byte offsets (adv_game 6.02)
constexpr size_t PL_PLACE = 0x18, PL_NEAR = 0x20, PL_REMOVE = 0x28, PL_MOVE_GROUP = 0x38, PL_ROTATE_GROUP = 0x40, PL_FORMATION = 0x60;
constexpr size_t DIV_SET_FLAGS = 0xF0; // i_divisions: flags = (flags & ~clear) | set ("prepare ambush")
constexpr size_t DIV_FIRE_SECTOR = 0x320; // i_divisions: dragged fire sector / facing, also used during battle
constexpr size_t TAC_TURN = 0xA8; // i_tactics: "turn to face" drag; skips issue_order, also used during battle
constexpr size_t SEL_MOUNT = 0x120; // i_select: mount/dismount button, flips every soldier's state and then re-places the squad
constexpr size_t OFF_SELECT = 0x270, OFF_DIVISIONS = 0x290, OFF_TACTICS = 0x2F8, OFF_PLACER = 0x340, OFF_OBJMAN = 0x60;

#pragma pack(push, 1)
struct Event {
    uint32_t magic;
    uint8_t  op;
    uint8_t  b1, b2;
    uint8_t  has_b;   // vector b was non-null
    uint8_t  sender;  // slot that made the move
    uint8_t  pad[3];
    uint32_t handle;
    uint32_t u1, u2, u3;
    float    f;
    float    a[4], b[4];
    uint32_t count;   // object ids (OP_MOUNT: squad handles) that follow
};
#pragma pack(pop)

using Place_t    = uint8_t(__fastcall*)(void*, uint32_t, const float*, const float*, uint8_t);
using Near_t     = uint8_t(__fastcall*)(void*, uint32_t, const float*, uint32_t, float, const float*, uint32_t);
using Remove_t   = uint8_t(__fastcall*)(void*, uint32_t);
using MoveGrp_t  = int(__fastcall*)(void*, void*, const float*, const float*, uint8_t);
using RotGrp_t   = void(__fastcall*)(void*, void*, const float*);
using Form_t     = uint8_t(__fastcall*)(void*, uint32_t, uint32_t, uint32_t, float, uint32_t, uint8_t, uint8_t);
using SetFlags_t = uint32_t(__fastcall*)(void*, uint32_t, uint32_t, uint32_t);
using Sector_t   = float(__fastcall*)(void*, uint32_t, const float*, const float*, uint32_t, uint8_t);
using Turn_t     = void(__fastcall*)(void*, const float*, float, void*);
using Mount_t    = void(__fastcall*)(void*, uint8_t);

Place_t    o_place = nullptr;
Near_t     o_near = nullptr;
Remove_t   o_remove = nullptr;
MoveGrp_t  o_move = nullptr;
RotGrp_t   o_rotate = nullptr;
Form_t     o_form = nullptr;
SetFlags_t o_flags = nullptr;
Sector_t   o_sector = nullptr;
Turn_t     o_turn = nullptr;
Mount_t    o_mount = nullptr;

uintptr_t g_ui_lo = 0, g_ui_hi = 0;
bool g_installed = false;
thread_local bool tl_replaying = false;

struct ObjArray { void** ptr; uint32_t pad; uint32_t count; uint32_t cap; uint32_t pad2; };

// Only calls made by the interface module are a player's action; the engine's own loading and auto-placement
// already run identically on both PCs.
bool may_share() {
    return !tl_replaying && !engine::in_lockstep_tick() && coop::LockstepManager::instance().is_lockstep_active();
}

bool is_player_action(void* ret) {
    const auto r = reinterpret_cast<uintptr_t>(ret);
    return r >= g_ui_lo && r < g_ui_hi && may_share();
}

Event make(Op op, uint32_t handle) {
    Event e{};
    e.magic = EVENT_MAGIC;
    e.op = op;
    e.handle = handle;
    e.sender = static_cast<uint8_t>(coop::LockstepManager::instance().slot());
    return e;
}

void send(Event& e, const uint32_t* ids = nullptr, uint32_t n = 0) {
    e.count = n;
    std::vector<uint8_t> buf(sizeof(e) + n * 4);
    memcpy(buf.data(), &e, sizeof(e));
    if (n) memcpy(buf.data() + sizeof(e), ids, n * 4);
    coop::LockstepManager::instance().on_local_order_captured(buf.data(), buf.size());
}

uint32_t read_ids(void* arr, uint32_t* out) {
    __try {
        auto* a = static_cast<ObjArray*>(arr);
        if (!a || !a->ptr || a->count > MAX_UNITS) return 0;
        uint32_t n = 0;
        for (uint32_t i = 0; i < a->count; ++i)
            if (a->ptr[i]) out[n++] = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(a->ptr[i]) + 0x70);
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

uint8_t __fastcall D_Place(void* pl, uint32_t h, const float* pos, const float* dir, uint8_t flag) {
    if (!is_player_action(_ReturnAddress())) return o_place(pl, h, pos, dir, flag);
    Event e = make(OP_PLACE, h);
    memcpy(e.a, pos, 16);
    if (dir) { memcpy(e.b, dir, 16); e.has_b = 1; }
    e.b1 = flag;
    send(e);
    return 1;
}

uint8_t __fastcall D_Near(void* pl, uint32_t h, const float* pos, uint32_t mode, float radius, const float* dir, uint32_t arg) {
    if (!is_player_action(_ReturnAddress())) return o_near(pl, h, pos, mode, radius, dir, arg);
    Event e = make(OP_NEAR, h);
    memcpy(e.a, pos, 16);
    if (dir) { memcpy(e.b, dir, 16); e.has_b = 1; }
    e.u1 = mode;
    e.u2 = arg;
    e.f = radius;
    send(e);
    return 1;
}

uint8_t __fastcall D_Remove(void* pl, uint32_t h) {
    if (!is_player_action(_ReturnAddress())) return o_remove(pl, h);
    Event e = make(OP_REMOVE, h);
    send(e);
    return 1;
}

int __fastcall D_MoveGroup(void* pl, void* units, const float* pos, const float* dir, uint8_t flag) {
    if (!is_player_action(_ReturnAddress())) return o_move(pl, units, pos, dir, flag);
    static uint32_t ids[MAX_UNITS]; // main thread only
    if (uint32_t n = read_ids(units, ids)) {
        Event e = make(OP_MOVE_GROUP, 0);
        memcpy(e.a, pos, 16);
        if (dir) { memcpy(e.b, dir, 16); e.has_b = 1; }
        e.b1 = flag;
        send(e, ids, n);
    }
    return 0; // number of squads that could not be placed
}

void __fastcall D_RotateGroup(void* pl, void* units, const float* dir) {
    if (!is_player_action(_ReturnAddress())) { o_rotate(pl, units, dir); return; }
    static uint32_t ids[MAX_UNITS];
    if (uint32_t n = read_ids(units, ids)) {
        Event e = make(OP_ROTATE_GROUP, 0);
        memcpy(e.a, dir, 16);
        send(e, ids, n);
    }
}

uint8_t __fastcall D_Formation(void* pl, uint32_t mode, uint32_t h, uint32_t form, float f, uint32_t flags, uint8_t b1, uint8_t b2) {
    if (!is_player_action(_ReturnAddress())) return o_form(pl, mode, h, form, f, flags, b1, b2);
    Event e = make(OP_FORMATION, h);
    e.u1 = mode;
    e.u2 = form;
    e.u3 = flags;
    e.f = f;
    e.b1 = b1;
    e.b2 = b2;
    send(e);
    return 1;
}

uint32_t __fastcall D_SetFlags(void* div, uint32_t h, uint32_t set, uint32_t clear) {
    if (!is_player_action(_ReturnAddress())) return o_flags(div, h, set, clear);
    Event e = make(OP_SQUAD_FLAGS, h);
    e.u1 = set;
    e.u2 = clear;
    send(e);
    return set;
}

float __fastcall D_FireSector(void* div, uint32_t h, const float* from, const float* to, uint32_t mode, uint8_t preview) {
    if (preview || !is_player_action(_ReturnAddress())) return o_sector(div, h, from, to, mode, preview);
    Event e = make(OP_FIRE_SECTOR, h);
    memcpy(e.a, from, 16);
    memcpy(e.b, to, 16);
    e.has_b = 1;
    e.u1 = mode;
    send(e);
    return o_sector(div, h, from, to, mode, 1); // same result without storing it
}

void __fastcall D_Turn(void* tac, const float* dir, float angle, void* units) {
    if (!is_player_action(_ReturnAddress())) { o_turn(tac, dir, angle, units); return; }
    static uint32_t ids[MAX_UNITS];
    if (uint32_t n = read_ids(units, ids)) {
        Event e = make(OP_TURN, 0);
        memcpy(e.a, dir, 16);
        e.f = angle;
        send(e, ids, n);
    }
}

uint32_t read_selected_squads(void* sel, uint32_t* out) {
    __try {
        auto* s = static_cast<uint8_t*>(sel);
        if (*reinterpret_cast<uint32_t*>(s + 0x85C)) return 0; // the game ignores the button in this state
        const uint32_t n = *reinterpret_cast<uint32_t*>(s + 0x47C);
        const uint32_t* h = *reinterpret_cast<uint32_t**>(s + 0x470);
        if (!h || n > MAX_UNITS) return 0;
        memcpy(out, h, n * 4);
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void __fastcall D_Mount(void* sel, uint8_t mount) {
    // Only the interface calls this, but through a tail jump, so the return address is in another module.
    if (!may_share()) { o_mount(sel, mount); return; }
    static uint32_t squads[MAX_UNITS];
    if (uint32_t n = read_selected_squads(sel, squads)) {
        Event e = make(OP_MOUNT, 0);
        e.b1 = mount;
        send(e, squads, n);
    }
}

// Same steps as the game's button (adv_interf+0x62600), for the sender's squads instead of the local selection.
void mount_squad(void* div, void* pl, uint32_t h, uint8_t mount) {
    void** dvt = *reinterpret_cast<void***>(div);
    auto* squad = static_cast<uint8_t*>(reinterpret_cast<void*(__fastcall*)(void*, uint32_t)>(dvt[0x58 / 8])(div, h));
    if (!squad || squad[0x451]) return;
    auto* units = static_cast<ObjArray*>(reinterpret_cast<void*(__fastcall*)(void*, uint32_t, uint32_t, uint32_t)>(dvt[0x60 / 8])(div, h, 1, 0));
    if (!units || !units->count) return;
    for (uint32_t i = 0; i < units->count; ++i) {
        void* o = units->ptr[i];
        reinterpret_cast<void(__fastcall*)(void*, uint8_t)>((*reinterpret_cast<void***>(o))[0x350 / 8])(o, mount);
    }
    void* lead = units->ptr[0];
    const float* pos = reinterpret_cast<const float*(__fastcall*)(void*)>((*reinterpret_cast<void***>(lead))[0x58 / 8])(lead);
    o_place(pl, h, pos, nullptr, 0);
}

void* field(void* obj, size_t off) { return obj ? *reinterpret_cast<void**>(static_cast<uint8_t*>(obj) + off) : nullptr; }

// Returns the number of units resolved, or -1 on an access violation.
int execute(void* intereff, const Event& e, const uint32_t* ids, void** objs) {
    __try {
        void* pl = field(intereff, OFF_PLACER);
        void* div = field(intereff, OFF_DIVISIONS);
        alignas(16) float a[4], b[4];
        memcpy(a, e.a, 16);
        memcpy(b, e.b, 16);
        const float* pb = e.has_b ? b : nullptr;
        ObjArray arr{objs, 0, 0, 0, 0};
        if (e.op == OP_MOVE_GROUP || e.op == OP_ROTATE_GROUP || e.op == OP_TURN) {
            void* om = field(intereff, OFF_OBJMAN);
            if (!om) return 0;
            using FindObj_t = void*(__fastcall*)(void*, uint32_t);
            auto find = reinterpret_cast<FindObj_t>((*reinterpret_cast<void***>(om))[0x178 / 8]);
            for (uint32_t i = 0; i < e.count; ++i)
                if (void* o = find(om, ids[i])) objs[arr.count++] = o;
            arr.cap = arr.count;
            if (!arr.count) return 0;
        }
        switch (e.op) {
        case OP_PLACE:        o_place(pl, e.handle, a, pb, e.b1); break;
        case OP_NEAR:         o_near(pl, e.handle, a, e.u1, e.f, pb, e.u2); break;
        case OP_REMOVE:       o_remove(pl, e.handle); break;
        case OP_MOVE_GROUP:   o_move(pl, &arr, a, pb, e.b1); break;
        case OP_ROTATE_GROUP: o_rotate(pl, &arr, a); break;
        case OP_FORMATION:    o_form(pl, e.u1, e.handle, e.u2, e.f, e.u3, e.b1, e.b2); break;
        case OP_SQUAD_FLAGS:  o_flags(div, e.handle, e.u1, e.u2); break;
        case OP_FIRE_SECTOR:  o_sector(div, e.handle, a, b, e.u1, 0); break;
        case OP_TURN:         o_turn(field(intereff, OFF_TACTICS), a, e.f, &arr); break;
        case OP_MOUNT:        for (uint32_t i = 0; i < e.count; ++i) mount_squad(div, pl, ids[i], e.b1); break;
        default: return 0;
        }
        return static_cast<int>(arr.count ? arr.count : 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// The interface refreshes its selection markers right after placing; our placement happens a little later.
void refresh_selection(void* intereff) {
    __try {
        void* sel = field(intereff, OFF_SELECT);
        if (sel) reinterpret_cast<void(__fastcall*)(void*)>((*reinterpret_cast<void***>(sel))[0x110 / 8])(sel);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

} // namespace

void install(void* intereff, uintptr_t base) {
    if (g_installed || !intereff || !base) return;
    void* pl = field(intereff, OFF_PLACER);
    void* div = field(intereff, OFF_DIVISIONS);
    if (!pl || !div) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    g_ui_lo = base;
    g_ui_hi = base + nt->OptionalHeader.SizeOfImage;
    auto swap = [](void* obj, size_t off, auto detour, auto& orig) {
        return hook::swap_vtable_slot(obj, off, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&orig));
    };
    bool ok = swap(pl, PL_PLACE, &D_Place, o_place);
    ok &= swap(pl, PL_NEAR, &D_Near, o_near);
    ok &= swap(pl, PL_REMOVE, &D_Remove, o_remove);
    ok &= swap(pl, PL_MOVE_GROUP, &D_MoveGroup, o_move);
    ok &= swap(pl, PL_ROTATE_GROUP, &D_RotateGroup, o_rotate);
    ok &= swap(pl, PL_FORMATION, &D_Formation, o_form);
    ok &= swap(div, DIV_SET_FLAGS, &D_SetFlags, o_flags);
    ok &= swap(div, DIV_FIRE_SECTOR, &D_FireSector, o_sector);
    ok &= swap(field(intereff, OFF_TACTICS), TAC_TURN, &D_Turn, o_turn);
    ok &= swap(field(intereff, OFF_SELECT), SEL_MOUNT, &D_Mount, o_mount);
    g_installed = true;
    LOG_INFO("Shared deployment hooks installed (ok=%d)", ok ? 1 : 0);
}

bool dispatch(void* intereff, const uint8_t* data, uint32_t len, bool battle) {
    if (!data || len < sizeof(Event)) return false;
    Event e;
    memcpy(&e, data, sizeof(e));
    if (e.magic != EVENT_MAGIC) return false;
    if (e.count > MAX_UNITS || len < sizeof(e) + e.count * 4) {
        LOG_WARN("Ignoring malformed deployment event (%u bytes)", len);
        return true;
    }
    if (!g_installed) {
        LOG_ERROR("Deployment event received before its hooks were installed");
        return true;
    }
    if (battle && e.op != OP_SQUAD_FLAGS && e.op != OP_FIRE_SECTOR && e.op != OP_TURN) return true; // arrived after the battle began: skipped on both PCs
    std::vector<uint32_t> ids(e.count + 1);
    std::vector<void*> objs(e.count + 1);
    if (e.count) memcpy(ids.data(), data + sizeof(e), e.count * 4);
    tl_replaying = true;
    const int n = execute(intereff, e, ids.data(), objs.data());
    tl_replaying = false;
    LOG_INFO("Deployment move op=%u from slot %u: squad=%08X units=%u done=%d", e.op, e.sender, e.handle, e.count, n);
    if (n > 0 && e.sender == coop::LockstepManager::instance().slot()) refresh_selection(intereff);
    return true;
}

} // namespace gtmf::place_sync
