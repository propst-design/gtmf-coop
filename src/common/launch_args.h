#pragma once
#include <string>

namespace gtmf::launch_args {

constexpr char TAC_PROGPACK[] = "tacgame.progpack";
constexpr char TAC_IMAGE[]    = "data\\common\\shared\\config\\tacgame_image.cfgpack";

// A co-op battle has to run in the engine's own deterministic mode, which it enters for track_rec=1 on the command line.
// The battle image must stay the first argument: the engine takes the first one as the battle to load, whatever it is.
inline std::string with_deterministic_mode(const std::string& cmd) {
    std::string low = cmd;
    for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    const size_t at = low.find(TAC_PROGPACK);
    if (at == std::string::npos || low.find("track_rec") != std::string::npos || low.find("track_play") != std::string::npos) return cmd;
    size_t end = cmd.size();
    while (end && (cmd[end - 1] == ' ' || cmd[end - 1] == '\t')) --end;
    std::string out = cmd.substr(0, end);
    if (low.find(',', at) == std::string::npos) out += std::string(",") + TAC_IMAGE;
    return out + ",track_rec=1";
}

} // namespace gtmf::launch_args
