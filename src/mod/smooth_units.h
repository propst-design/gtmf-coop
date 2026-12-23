#pragma once
#include <cstdint>

// Draws units gliding between lockstep turns. Only matrices the renderer has already copied into its own buffers
// are changed; the simulation's poses, positions and random numbers are never written. Costs one turn of visual delay.
namespace gtmf::smooth_units {
void install(uintptr_t basic_render, uintptr_t adv_render, uintptr_t adv_game, uintptr_t basic_game); // idempotent
void on_frame(bool lockstep, bool had_turn); // once per outer frame, before anything is simulated or drawn
void before_camera_tick(void* camera);       // keeps a followed unit and the camera gliding together
void resubmit_tracks(void* pileff);          // on a frame without a turn, once the link list has been emptied

// On a frame without a turn, draw shells, tracers and their smoke trails at their glided positions.
void redraw_tracers();          // on a frame without a turn, after i_pileff cleared its link buffers
bool active();
}
