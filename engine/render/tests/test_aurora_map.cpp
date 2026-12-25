// The aurora's sky map (src/aurora_map.h): which rows a frame draws again.
#include "aurora_map.h"
#include "giant_test.h"

#include <algorithm>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::render;

GIANT_TEST("render: the aurora's map is drawn whole at first and when its pole or clock jumps") {
    AuroraMap map;
    const auto whole = [](const AuroraRows& r) { return r.first == 0 && r.count == k_aurora_map_size; };
    GIANT_CHECK(whole(aurora_rows(map, 0.5f, 0.0f, -1.0f, 10.0)));
    GIANT_CHECK(!whole(aurora_rows(map, 0.5f, 0.0f, -1.0f, 10.016)));
    GIANT_CHECK(whole(aurora_rows(map, 0.5f, 0.1f, -1.0f, 10.048)));
    GIANT_CHECK(whole(aurora_rows(map, 0.5f, 0.1f, -0.9f, 10.064)));
    GIANT_CHECK(whole(aurora_rows(map, 0.5f, 0.1f, -0.9f, 900.0)));
    GIANT_CHECK(whole(aurora_rows(map, 0.5f, 0.1f, -0.9f, 899.0))); // back
    GIANT_CHECK(whole(aurora_rows(map, 0.5f, 0.1f, -0.9f, std::numeric_limits<double>::infinity()))); // (0)
    GIANT_CHECK(aurora_rows(map, 0.5f, 0.1f, -0.9f, std::numeric_limits<double>::quiet_NaN()).count == 0); // (0 still)
}

GIANT_TEST("render: a turning aurora is a quarter of the map a frame, and sharp again the frame it stops") {
    AuroraMap map;
    aurora_rows(map, 0.2f, 0.0f, -1.0f, 10.0);
    double time = 10.0;
    float strength = 0.2f;
    for (int i = 0; i < 100; ++i) {
        const AuroraRows rows = aurora_rows(map, strength += 0.005f, 0.0f, -1.0f, time += 1.0 / 60.0);
        GIANT_CHECK(map.side == k_aurora_map_size / 2 && rows.first == 0 && rows.count == map.side);
    }
    const AuroraRows sharp = aurora_rows(map, strength, 0.0f, -1.0f, time += 1.0 / 60.0);
    GIANT_CHECK(map.side == k_aurora_map_size && sharp.first == 0 && sharp.count == k_aurora_map_size);
    GIANT_CHECK(aurora_rows(map, strength, 0.0f, -1.0f, time += 1.0 / 60.0).count == k_aurora_map_size / k_aurora_map_strips);
    // Stopped in a pause as well.
    aurora_rows(map, 0.1f, 0.0f, -1.0f, time);
    GIANT_CHECK(aurora_rows(map, 0.1f, 0.0f, -1.0f, time).count == k_aurora_map_size);
    // A plan that never reached the GPU (a copy thrown away) leaves the map as it was.
    AuroraMap fresh;
    AuroraMap lost = fresh;
    aurora_rows(lost, 1.0f, 0.0f, -1.0f, time);
    GIANT_CHECK(aurora_rows(fresh, 1.0f, 0.0f, -1.0f, time).count == k_aurora_map_size);
}

GIANT_TEST("render: no row of the aurora's map lags by more than its age, at any frame rate, and none are drawn in a pause") {
    for (const double frame : {1.0 / 240.0, 1.0 / 60.0, 1.0 / 30.0, 0.07, 0.2, 0.49, 0.8}) {
        AuroraMap map;
        std::vector<double> drawn(k_aurora_map_size, -1.0e9);
        double time = 5.0;
        u32 most = 0;
        for (int i = 0; i < 400; ++i, time += frame) {
            const AuroraRows rows = aurora_rows(map, 1.0f, 0.0f, -1.0f, time);
            GIANT_CHECK(rows.first % 8 == 0 && rows.count % 8 == 0 && rows.first + rows.count <= k_aurora_map_size);
            for (u32 r = rows.first; r < rows.first + rows.count; ++r) drawn[r] = time;
            if (i > 0) most = std::max(most, rows.count);
            double oldest = time;
            for (const double d : drawn) oldest = std::min(oldest, d);
            // (Twice the age at the worst: a strip started just after it was passed.)
            GIANT_CHECK(time - oldest <= 2.0 * k_aurora_map_age);
        }
        if (frame < 0.05) GIANT_CHECK(most == k_aurora_map_size / k_aurora_map_strips); // an eighth a frame, never more
        // Paused: what lags is caught up in a round, then nothing.
        time -= frame;
        u32 caught = 0;
        for (u32 i = 0; i < k_aurora_map_strips; ++i) caught += aurora_rows(map, 1.0f, 0.0f, -1.0f, time).count;
        GIANT_CHECK(caught <= k_aurora_map_size);
        GIANT_CHECK(aurora_rows(map, 1.0f, 0.0f, -1.0f, time).count == 0);
    }
}
