#pragma once

// Mouse, menu and selection code runs on one PC only, between turns, but can draw from the generators the battle uses
// (seen: i_divisions, 6 extra numbers on one PC while arranging troops). Everything drawn inside this scope is undone.
namespace gtmf::local_rng {

class Scope {
public:
    // keep_digging: this frame ran a turn, so trench digging inside the interface update is part of the battle.
    Scope(void* objman, bool active, bool keep_digging, const char* where);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    void*       m_objman = nullptr; // null = not guarding
    bool        m_keep_digging = false;
    const char* m_where = "";
};

} // namespace gtmf::local_rng
