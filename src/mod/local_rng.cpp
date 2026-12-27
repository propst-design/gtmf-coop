#include "local_rng.h"
#include "../common/log.h"
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace gtmf::local_rng {
namespace {

struct Node { // the engine's registry of battle generators, a std::map (i_objman+0x2598)
    Node*       left;
    Node*       parent;
    Node*       right;
    uint8_t     color, is_nil, pad[6];
    uint32_t*   state4;
    uint64_t    unk28, unk30;
    const char* name;
    uint32_t    code;
};

constexpr uint32_t MAX_GEN = 16384;
struct Saved { uint32_t* at; uint32_t s[4]; };
Saved    g_saved[MAX_GEN]; // main thread only
uint32_t g_count = 0;
bool     g_busy = false;
uint32_t g_logged = 0;

Node* next(Node* cur) {
    if (!cur->right->is_nil) {
        cur = cur->right;
        while (!cur->left->is_nil) cur = cur->left;
        return cur;
    }
    Node* p = cur->parent;
    while (!p->is_nil && cur == p->right) { cur = p; p = p->parent; }
    return p;
}

Node* first(void* objman) {
    Node* head = *reinterpret_cast<Node**>(reinterpret_cast<uintptr_t>(objman) + 0x2598);
    return head ? head->left : nullptr;
}

bool save(void* objman) {
    __try {
        g_count = 0;
        for (Node* n = first(objman); n && !n->is_nil; n = next(n)) {
            if (!n->state4) continue;
            if (g_count == MAX_GEN) {
                static bool told = false;
                if (!told) { told = true; LOG_ERROR("More than %u random generators: local input can now change the battle", MAX_GEN); }
                return false;
            }
            Saved& e = g_saved[g_count++];
            e.at = n->state4;
            memcpy(e.s, n->state4, 16);
        }
        return g_count != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool is_digging(const char* name) {
    return name && (!strcmp(name, "trencher") || !strcmp(name, "aicolonel"));
}

// Walks the registry again instead of trusting the saved pointers: a generator can be gone by now.
uint32_t restore(void* objman, bool keep_digging, char* name, size_t cap) {
    uint32_t changed = 0;
    __try {
        uint32_t i = 0;
        for (Node* n = first(objman); n && !n->is_nil; n = next(n)) {
            if (!n->state4) continue;
            uint32_t k = i;
            if (k >= g_count || g_saved[k].at != n->state4)
                for (k = 0; k < g_count && g_saved[k].at != n->state4; ++k) {}
            if (k == g_count) continue; // new
            i = k + 1;
            if (!memcmp(g_saved[k].s, n->state4, 16)) continue;
            if (keep_digging && is_digging(n->name)) continue;
            if (!changed++ && n->name) strncpy_s(name, cap, n->name, _TRUNCATE);
            memcpy(n->state4, g_saved[k].s, 16);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return changed;
}

} // namespace

Scope::Scope(void* objman, bool active, bool keep_digging, const char* where) {
    if (!active || !objman || g_busy || !save(objman)) return;
    g_busy = true;
    m_objman = objman;
    m_keep_digging = keep_digging;
    m_where = where;
}

Scope::~Scope() {
    if (!m_objman) return;
    g_busy = false;
    char name[40] = {};
    const uint32_t n = restore(m_objman, m_keep_digging, name, sizeof(name));
    if (n && g_logged < 40) {
        ++g_logged;
        LOG_INFO("Local %s used random numbers of %u battle generator(s), first '%s': undone", m_where, n, name);
    }
}

} // namespace gtmf::local_rng
