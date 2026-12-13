// The Engine panel's GPU pass rows hold still while passes come and go (steady_passes.h).
#include "../src/steady_passes.h"

#include "giant_test.h"

using namespace giant;
using namespace giant::editor;

namespace {
std::vector<rhi::GpuTiming> passes(std::initializer_list<const char*> names) {
    std::vector<rhi::GpuTiming> out;
    float ms = 1.0f;
    for (const char* n : names) out.push_back({n, ms++});
    return out;
}
std::vector<std::string> names(const std::vector<ShownPass>& shown) {
    std::vector<std::string> out;
    for (const ShownPass& r : shown) out.push_back(r.name);
    return out;
}
} // namespace

GIANT_TEST("steady passes: a pass run in some frames only keeps its row, in run order, at 0 ms between") {
    std::vector<ShownPass> shown;
    steady_passes(shown, passes({"culling", "raster", "shading"}), 1, 600);
    GIANT_CHECK((names(shown) == std::vector<std::string>{"culling", "raster", "shading"}));
    // Skinning runs this frame only: it comes in where it ran.
    steady_passes(shown, passes({"skin", "culling", "skin relief", "raster", "shading"}), 2, 600);
    GIANT_CHECK((names(shown) == std::vector<std::string>{"skin", "culling", "skin relief", "raster", "shading"}));
    // Not run the next frame: the rows stay, those two at 0 ms.
    steady_passes(shown, passes({"culling", "raster", "shading"}), 3, 600);
    GIANT_CHECK((names(shown) == std::vector<std::string>{"skin", "culling", "skin relief", "raster", "shading"}));
    GIANT_CHECK(shown[0].ms == 0.0f && shown[2].ms == 0.0f);
    GIANT_CHECK(shown[1].ms == 1.0f && shown[3].ms == 2.0f && shown[4].ms == 3.0f);
    // Gone for longer than kept: its row goes.
    steady_passes(shown, passes({"culling", "raster", "shading"}), 3 + 601, 600);
    GIANT_CHECK((names(shown) == std::vector<std::string>{"culling", "raster", "shading"}));
}
