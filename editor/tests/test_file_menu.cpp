// The worlds the File menu offers (ui/file_menu.h).
#include "../src/asset_index.h"
#include "../src/ui/file_menu.h"

#include "giant_test.h"

#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;

GIANT_TEST("file menu: the worlds in the working folder, by path, and nothing else") {
    AssetIndex index;
    index.types = default_asset_types().all();
    u32 world = 0, data = 0;
    for (u32 i = 0; i < index.types.size(); ++i) {
        if (index.types[i].name == "world") world = i;
        if (index.types[i].name == "data") data = i;
    }
    GIANT_CHECK(world != data && worlds_of(index).empty());
    const auto add = [&](const char* path, u32 type) {
        AssetEntry e;
        e.path = path;
        e.type = type;
        index.entries.push_back(e);
    };
    add("worlds/town", world);
    add("worlds/town.json", data);
    add("a wood", world);
    GIANT_CHECK(worlds_of(index) == (std::vector<std::string>{"a wood", "worlds/town"}));
}
