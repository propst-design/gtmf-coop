#pragma once
// malloc hands out whatever the last owner left behind, which differs between two PCs. Any engine object that reads a
// field it never set would then behave differently on each. In lockstep the battle modules get zeroed memory instead.
namespace gtmf::clean_memory {
void install(); // idempotent; hooks the malloc imports of the battle modules that are loaded
void remove();
}
