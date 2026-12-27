#pragma once
// Hooks for the automated two-instance test (build.bat --self-test). A normal build contains none of this.
#ifdef GTMF_COOP_SELFTEST
#include <cstddef>
#include <cstdint>
namespace gtmf::self_test {
using IssueOrderFn = int(__fastcall*)(void* intereff, uint8_t play_snd, void* ord, void* units, void* mods, uint8_t f1, uint8_t f2);
bool  off(const char* safeguard);                                     // GTMF_TEST_OFF=opts,smooth
float camera_offset();                                                // GTMF_TEST_FAR=1500 (m)
void  poll(int slot, bool is_tacgame);                                // GTMF_TEST_READY (s), _SPEED (x100, or "cycle"), _PAUSE (s)
void  before_step(void* objman, uint32_t turn);                       // GTMF_TEST_BREAK=turn: flips one bit of the simulation
void  show_smoke_kinds(const uint8_t* kinds, uint32_t count, size_t stride, size_t fourcc, size_t limit);
void  give_orders(void* intereff, IssueOrderFn issue, bool started);  // GTMF_TEST_ORDERS=ms between orders
}
#define SELF_TEST(call)     ::gtmf::self_test::call
#define SELF_TEST_OFF(name) ::gtmf::self_test::off(name)
#define SELF_TEST_FAR       ::gtmf::self_test::camera_offset()
#else
#define SELF_TEST(call)     ((void)0)
#define SELF_TEST_OFF(name) false
#define SELF_TEST_FAR       0.0f
#endif
