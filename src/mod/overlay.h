#pragma once

namespace gtmf::overlay {

bool init();
void ensure_hwnd_subclassed_early();
void on_main_hwnd_created(void* hwnd);
void shutdown();

} // namespace gtmf::overlay
