#pragma once
#include "../common/protocol.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gtmf::diag_capture {
// Simulation thread, once per executed lockstep turn, after the tick has fully settled. Read-only.
void on_turn(void* objman, void* intereff, uint32_t turn, uint32_t sim_ms, bool battle,
             const std::vector<std::vector<uint8_t>>& events, const uint16_t fp[4]);
// Simulation thread: marks the end of a turn stage (see diag::stage_name) so random draws can be attributed to it.
void mark_stage(void* objman, int stage);
// IPC thread. Returns true if the message was a diagnostics message.
bool on_message(proto::MsgType type, const uint8_t* data, size_t len);
uint16_t fp_mode(); // current thread's MXCSR without sticky exception flags
std::string hud_text();
// Newest turn both PCs were compared on (0 = none) and whether their units differed on it.
struct UnitMatch { uint32_t turn; bool differ; };
UnitMatch unit_match();
}
