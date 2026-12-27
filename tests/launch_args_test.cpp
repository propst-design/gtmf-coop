#include "../src/common/launch_args.h"
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { printf("launch_args_test FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

int main() {
    using gtmf::launch_args::with_deterministic_mode;
    // Started by the bridge: no battle named, so the image has to be added in front of the switch.
    CHECK(with_deterministic_mode("\"starter_x64.exe\" root\\programs\\tacgame.progpack") ==
          "\"starter_x64.exe\" root\\programs\\tacgame.progpack,data\\common\\shared\\config\\tacgame_image.cfgpack,track_rec=1");
    // Started by the campaign menu: every argument stays where it was.
    const std::string menu = "\"starter_x64.exe\" root\\programs\\tacgame.progpack, data\\common\\shared\\config\\tacgame_image.cfgpack, users\\profiles, cloud, *:*, 0, 1";
    CHECK(with_deterministic_mode(menu + "  ") == menu + ",track_rec=1");
    // Already in that mode, watching a recording, or not a battle at all: untouched.
    CHECK(with_deterministic_mode(menu + ", track_rec=1") == menu + ", track_rec=1");
    CHECK(with_deterministic_mode(menu + ",TRACK_PLAY") == menu + ",TRACK_PLAY");
    CHECK(with_deterministic_mode("\"starter_x64.exe\" root\\programs\\opgame.progpack") == "\"starter_x64.exe\" root\\programs\\opgame.progpack");
    CHECK(with_deterministic_mode("").empty());
    printf("launch_args_test: all passed\n");
}
