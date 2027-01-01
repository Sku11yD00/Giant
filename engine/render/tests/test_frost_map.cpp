#include "frost_map.h"

#include "giant_test.h"

#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::render;

GIANT_TEST("frost map: ferns all over the tile with clear glass between, every smaller level its mean, wrapping") {
    u32 levels = 0;
    const u32 size = k_frost_map_size;
    const std::vector<u8> map = frost_feathers(levels);
    GIANT_CHECK(levels == 11);
    usize bytes = 0;
    for (u32 s = size; s > 0; s /= 2) bytes += usize{s} * s;
    GIANT_CHECK(map.size() == bytes);
    if (map.size() != bytes) return;
    double sum = 0.0;
    u32 bright = 0, clear = 0;
    for (usize i = 0; i < usize{size} * size; ++i) {
        sum += map[i];
        bright += map[i] > 160 ? 1u : 0u;
        clear += map[i] < 16 ? 1u : 0u;
    }
    const double all = double(size) * size;
    const double mean = sum / (255.0 * all);
    GIANT_CHECK(mean > 0.25 && mean < 0.5);
    GIANT_CHECK(bright / all > 0.05 && clear / all > 0.1);
    // Ferns in every ninth of the tile (no bare patch a hand wide).
    for (u32 j = 0; j < 3; ++j) {
        for (u32 i = 0; i < 3; ++i) {
            double part = 0.0;
            const u32 third = size / 3;
            for (u32 y = j * third; y < (j + 1) * third; ++y) {
                for (u32 x = i * third; x < (i + 1) * third; ++x) part += map[usize{y} * size + x];
            }
            GIANT_CHECK(part / (255.0 * third * third) > 0.2);
        }
    }
    // It wraps: across its edges it changes no more than between neighbours inside.
    double across = 0.0, inside = 0.0;
    for (u32 y = 0; y < size; ++y) {
        across += std::abs(int(map[usize{y} * size]) - int(map[usize{y} * size + size - 1]));
        inside += std::abs(int(map[usize{y} * size + size / 2]) - int(map[usize{y} * size + size / 2 - 1]));
    }
    GIANT_CHECK(across < inside * 1.3);
    // The last level is the tile's mean (what a far pane shows).
    GIANT_CHECK(std::abs(map.back() / 255.0 - mean) < 0.02);
}
