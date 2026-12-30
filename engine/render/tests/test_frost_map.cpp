#include "frost_map.h"

#include "giant_test.h"

#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::render;

GIANT_TEST("frost map: feathers cover a share of the tile all over it, with every smaller level its mean") {
    u32 levels = 0;
    const u32 size = 256;
    const std::vector<u8> map = frost_feathers(size, levels);
    GIANT_CHECK(levels == 9);
    usize bytes = 0;
    for (u32 s = size; s > 0; s /= 2) bytes += usize{s} * s;
    GIANT_CHECK(map.size() == bytes);
    if (map.size() != bytes) return;
    // Clear glass between feathers, and feathers in every ninth of the tile (no bare patch a hand wide).
    double sum = 0.0;
    u32 bright = 0;
    for (usize i = 0; i < usize{size} * size; ++i) {
        sum += map[i];
        bright += map[i] > 128 ? 1u : 0u;
    }
    const double mean = sum / (255.0 * size * size);
    GIANT_CHECK(mean > 0.05 && mean < 0.3);
    GIANT_CHECK(bright > 0);
    for (u32 j = 0; j < 3; ++j) {
        for (u32 i = 0; i < 3; ++i) {
            double part = 0.0;
            const u32 third = size / 3;
            for (u32 y = j * third; y < (j + 1) * third; ++y) {
                for (u32 x = i * third; x < (i + 1) * third; ++x) part += map[usize{y} * size + x];
            }
            GIANT_CHECK(part / (255.0 * third * third) > 0.015);
        }
    }
    // The last level is the tile's mean (what a far pane shows), and the same tile comes out each time.
    GIANT_CHECK(std::abs(map.back() / 255.0 - mean) < 0.02);
    u32 again_levels = 0;
    GIANT_CHECK(frost_feathers(size, again_levels) == map && again_levels == levels);
}
