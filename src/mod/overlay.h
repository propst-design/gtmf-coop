#pragma once
#include <cstdint>

namespace gtmf::overlay {

bool init();
void ensure_hwnd_tracked_early();
bool is_menu_open();
bool handle_wnd_msg(void* hwnd, unsigned int msg, uintptr_t wp, intptr_t lp);
void shutdown();

} // namespace gtmf::overlay
