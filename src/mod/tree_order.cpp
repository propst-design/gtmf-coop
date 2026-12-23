#include "tree_order.h"
#include "lockstep.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace gtmf::tree_order {
namespace {

// Engine array: data, (unused here), count, capacity.
struct List { void* data; uint32_t pad; uint32_t count; uint32_t capacity; };
static_assert(offsetof(List, count) == 0x0C, "engine list layout");

struct Element { // tree+0x120, stride 0x38
    void* (__fastcall* object)(void* ctx, uint32_t index);
    void*    ctx;
    uint32_t index, id;
    uint8_t  cells[0x18];
    uint8_t  removed, pad[7];
};
static_assert(sizeof(Element) == 0x38 && offsetof(Element, removed) == 0x30, "engine element layout");

constexpr uintptr_t RVA_NEIGHBOUR_OBJECTS = 0x41500; // vt+0x40
constexpr uintptr_t RVA_NEIGHBOUR_IDS     = 0x41790; // vt+0x68
constexpr uintptr_t RVA_IN_CIRCLE         = 0x41A90; // vt+0x48
constexpr uintptr_t RVA_ALONG_SEGMENT     = 0x42A00; // vt+0x50

hook::InlineHook g_objects, g_ids, g_circle, g_segment;

bool lockstep() { return coop::LockstepManager::instance().is_lockstep_active(); }

const Element* elements(void* tree, uint32_t& n) {
    n = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(tree) + 0x12C);
    return *reinterpret_cast<const Element**>(static_cast<uint8_t*>(tree) + 0x120);
}

// What to sort by: the box the tree itself files the object under, {centre, half size}. Tree ids won't do, because
// puffs of dust and smoke take and free them in an order that differs between PCs; they only settle exact ties.
struct Key {
    float    box[6];
    uint32_t id;
    void*    object;
    bool operator<(const Key& o) const {
        const int c = memcmp(box, o.box, sizeof box);
        return c != 0 ? c < 0 : id < o.id;
    }
};

Key key_of(void* object, uint32_t id) {
    Key k{ {}, id, object };
    if (!object) return k;
    using BoxFn = const float* (__fastcall*)(void*);
    const float* b = (*reinterpret_cast<BoxFn**>(object))[1](object);
    k.box[0] = b[0]; k.box[1] = b[2]; k.box[2] = b[1];
    k.box[3] = b[4]; k.box[4] = b[6]; k.box[5] = b[5];
    return k;
}

void sort_objects(List* l, uint32_t from) {
    thread_local std::vector<Key> v;
    void** a = static_cast<void**>(l->data);
    v.clear();
    for (uint32_t i = from; i < l->count; ++i) v.push_back(key_of(a[i], 0));
    std::stable_sort(v.begin(), v.end());
    for (uint32_t i = 0; i < v.size(); ++i) a[from + i] = v[i].object;
}

void sort_ids(void* tree, List* l, uint32_t from) {
    thread_local std::vector<Key> v;
    uint32_t n = 0;
    const Element* e = elements(tree, n);
    uint32_t* a = static_cast<uint32_t*>(l->data);
    v.clear();
    for (uint32_t i = from; i < l->count; ++i) {
        const bool known = a[i] < n && !e[a[i]].removed && e[a[i]].object;
        v.push_back(key_of(known ? e[a[i]].object(e[a[i]].ctx, e[a[i]].index) : nullptr, a[i]));
    }
    std::sort(v.begin(), v.end());
    for (uint32_t i = 0; i < v.size(); ++i) a[from + i] = v[i].id;
}

void guarded_sort_objects(List* l, uint32_t from) {
    __try {
        if (l && l->data && l->count > from + 1) sort_objects(l, from);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void guarded_sort_ids(void* tree, List* l, uint32_t from) {
    __try {
        if (l && l->data && l->count > from + 1) sort_ids(tree, l, from);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void __fastcall Detour_NeighbourObjects(void* tree, uint32_t id, List* out, uint8_t whole) {
    const uint32_t from = out ? out->count : 0;
    reinterpret_cast<decltype(&Detour_NeighbourObjects)>(g_objects.trampoline)(tree, id, out, whole);
    if (lockstep()) guarded_sort_objects(out, from);
}

void __fastcall Detour_NeighbourIds(void* tree, uint32_t id, List* out, uint8_t whole, void* visited) {
    const uint32_t from = out ? out->count : 0;
    reinterpret_cast<decltype(&Detour_NeighbourIds)>(g_ids.trampoline)(tree, id, out, whole, visited);
    if (lockstep()) guarded_sort_ids(tree, out, from);
}

// Without a list of the caller's, the tree empties and returns its own.
List* __fastcall Detour_InCircle(void* tree, const float* centre, float radius, List* out) {
    const uint32_t from = out ? out->count : 0;
    List* l = reinterpret_cast<decltype(&Detour_InCircle)>(g_circle.trampoline)(tree, centre, radius, out);
    if (lockstep()) guarded_sort_objects(l, from);
    return l;
}

void __fastcall Detour_AlongSegment(void* tree, const float* segment, List* out) {
    const uint32_t from = out ? out->count : 0;
    reinterpret_cast<decltype(&Detour_AlongSegment)>(g_segment.trampoline)(tree, segment, out);
    if (lockstep()) guarded_sort_objects(out, from);
}

bool hook_at(hook::InlineHook& h, uintptr_t base, uintptr_t rva, void* detour, const uint8_t (&expect)[8], size_t len) {
    void* at = reinterpret_cast<void*>(base + rva);
    if (memcmp(at, expect, sizeof expect) != 0) {
        LOG_WARN("Neighbour order: unexpected code at basic_physic+0x%llX", static_cast<unsigned long long>(rva));
        return false;
    }
    return hook::install_inline(h, at, detour, len);
}

} // namespace

bool install(uintptr_t base) {
    if (!base) return false;
    if (g_ids.installed) return true;
    bool ok = hook_at(g_objects, base, RVA_NEIGHBOUR_OBJECTS, reinterpret_cast<void*>(&Detour_NeighbourObjects),
                      { 0x48,0x89,0x7C,0x24,0x20,0x41,0x56,0x48 }, 17);
    ok &= hook_at(g_ids, base, RVA_NEIGHBOUR_IDS, reinterpret_cast<void*>(&Detour_NeighbourIds),
                  { 0x40,0x55,0x56,0x41,0x54,0x41,0x57,0x48 }, 17);
    ok &= hook_at(g_circle, base, RVA_IN_CIRCLE, reinterpret_cast<void*>(&Detour_InCircle),
                  { 0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x6C }, 15);
    ok &= hook_at(g_segment, base, RVA_ALONG_SEGMENT, reinterpret_cast<void*>(&Detour_AlongSegment),
                  { 0x40,0x56,0x41,0x54,0x41,0x56,0x48,0x83 }, 14);
    LOG_INFO("Neighbour lists sorted by position in co-op: %s", ok ? "on" : "INCOMPLETE");
    return ok;
}

void remove() {
    for (auto* h : { &g_objects, &g_ids, &g_circle, &g_segment })
        if (h->installed) hook::remove_inline(*h);
}

} // namespace gtmf::tree_order
