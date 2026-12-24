#include "../src/common/mod_content.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
using namespace gtmf;
using namespace gtmf::content;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void put(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
static bool has(const std::string& s, const char* x) { return s.find(x) != std::string::npos; }

int main() {
    const fs::path root = fs::absolute("build\\mod_content_test_data");
    fs::remove_all(root);
    std::atomic<bool> run{true};
    const std::vector<std::string> addons = {"configs", "sounds"};
    fs::path pc[2] = {root / "host", root / "client"};
    for (auto& g : pc) {
        put(g / "data/addons/configs/desc.addpack", "d");
        put(g / "data/addons/configs/shared/packed_data/a.flatdata", std::string(3000000, 'a'));
        put(g / "data/addons/sounds/shared/packed_data/s.flatdata", "sound");
        put(g / "dinput8.dll", "coop");
        put(g / "winmm.dll", "trench");
    }
    Cache cache[2];
    auto wire = [&](int i, const std::vector<std::string>& a) {
        std::vector<Item> items;
        CHECK(collect(pc[i], a, cache[i], run, items));
        proto::ModContentPayload w;
        to_wire(items, w);
        return w;
    };
    auto diff = [&] { return describe_diff(wire(0, addons), wire(1, addons)); };

    CHECK(diff().empty());
    CHECK(wire(0, addons).count == 3);

    // Things that cannot change a battle stay quiet
    put(pc[1] / "data/addons/configs/readme.txt", "hi");
    put(pc[1] / "data/addons/configs/desc.engcfg2", "x");
    put(pc[1] / "data/addons/configs/loc_ger/text/t.textpack", "x");
    put(pc[1] / "dinput8.dll", "other build");
    put(pc[1] / "gtmf_trench.ini", "key=1");
    put(pc[1] / "dbghelp.dll", "loader");
    put(pc[1] / "gtmf_plugins/gtmf_tactical_qol/gtmf_tactical_qol.dll", "qol");
    CHECK(diff().empty());

    // Same name and same size, one byte different
    std::string changed(3000000, 'a');
    changed[2999999] = 'b';
    put(pc[1] / "data/addons/configs/shared/packed_data/a.flatdata", changed);
    CHECK(diff() == "DIFFERENT FILES: configs");
    put(pc[1] / "data/addons/configs/shared/packed_data/a.flatdata", std::string(3000000, 'a'));
    CHECK(diff().empty());

    // An extra or renamed file inside an addon
    put(pc[0] / "data/addons/sounds/shared/tabs/x.cfgpack", "1");
    CHECK(diff() == "DIFFERENT FILES: sounds");
    fs::remove_all(pc[0] / "data/addons/sounds/shared/tabs");

    // DLL mods: other version, missing, behind the plugin loader, and modkit
    put(pc[1] / "winmm.dll", "trench v2");
    CHECK(diff() == "DIFFERENT FILES: winmm.dll");
    fs::remove(pc[1] / "winmm.dll");
    put(pc[1] / "modkit/mods/Direct-Control.dll", "dc");
    put(pc[1] / "gtmf_plugins/other/other.dll", "o");
    std::string d = diff();
    CHECK(has(d, "HOST ONLY: winmm.dll")); CHECK(has(d, "CLIENT ONLY: direct-control.dll, other.dll"));
    fs::remove(pc[1] / "dbghelp.dll"); // nothing loads them now
    CHECK(diff() == "HOST ONLY: winmm.dll");
    fs::remove(pc[0] / "winmm.dll");
    CHECK(diff().empty());

    // Order, unknown contents, more mods than fit, and cancelling
    CHECK(!describe_diff(wire(0, {"configs", "sounds"}), wire(1, {"sounds", "configs"})).empty());
    proto::ModContentPayload none{};
    CHECK(describe_diff(none, wire(1, addons)).empty());
    std::vector<Item> many(40, Item{"m", 7, false}), many2 = many;
    many2[39].hash = 8;
    proto::ModContentPayload a, b;
    to_wire(many, a); to_wire(many2, b);
    CHECK(a.count == proto::MAX_MOD_PRINTS); CHECK(!describe_diff(a, b).empty());
    b.count = 255; // hostile or corrupt count must not read past the array
    describe_diff(a, b);
    run = false;
    std::vector<Item> items;
    Cache empty;
    CHECK(!collect(pc[0], addons, empty, run, items));

    fs::remove_all(root);
    printf("mod_content_test: all passed\n");
}
