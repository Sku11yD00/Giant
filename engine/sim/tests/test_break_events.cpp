#include "giant/sim/break_events.h"
#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <limits>

using namespace giant;
using namespace giant::sim;

namespace {
BreakEvent torn(const DVec3& at, float area, world::Surface s = world::Surface::concrete) {
    BreakEvent e;
    e.surface = s;
    e.at = at;
    e.area = area;
    e.size = 0.5f;
    e.spread = 0.5f;
    return e;
}
} // namespace

GIANT_TEST("break events: those near one another are told as one, of all their size; kinds and materials apart") {
    BreakEvents told;
    told.add(torn({0.2, 0.2, 0.2}, 1.0f));
    told.add(torn({1.2, 0.2, 0.2}, 3.0f));
    GIANT_CHECK(told.events().size() == 1);
    const BreakEvent& e = told.events()[0];
    GIANT_CHECK(e.count == 2 && std::fabs(e.area - 4.0f) < 1e-5f && std::fabs(e.at.x - 0.95) < 1e-5);
    GIANT_CHECK(e.at.x - static_cast<double>(e.spread) < -0.29 && e.at.x + static_cast<double>(e.spread) > 1.69); // (over both)
    told.add(torn({0.2, 0.2, 0.2}, 1.0f, world::Surface::glass));
    told.add(torn({9.0, 0.2, 0.2}, 1.0f));
    BreakEvent landed = torn({0.2, 0.2, 0.2}, 0.0f);
    landed.kind = BreakKind::landed;
    landed.impulse = 100.0f;
    told.add(landed);
    GIANT_CHECK(told.events().size() == 4 && told.told() == 5);
    told.clear();
    GIANT_CHECK(told.events().empty());
    told.add(torn({0.2, 0.2, 0.2}, 1.0f));
    GIANT_CHECK(told.events().size() == 1 && told.events()[0].count == 1);
}

GIANT_TEST("break events: bad numbers are left out, a flood is held to the most, cheaply, and none of its size is lost") {
    BreakEvents told;
    BreakEvent bad = torn({0.0, 0.0, 0.0}, std::numeric_limits<float>::quiet_NaN());
    told.add(bad);
    bad = torn({std::numeric_limits<double>::infinity(), 0.0, 0.0}, 1.0f);
    told.add(bad);
    GIANT_CHECK(told.events().empty());
    const auto from = std::chrono::steady_clock::now();
    for (int k = 0; k < 100000; ++k) {
        told.add(torn({(k % 100) * 1.0, (k / 100 % 20) * 1.0, (k / 2000) * 1.0}, 1.0f));
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    double area = 0.0;
    for (const BreakEvent& e : told.events()) {
        area += static_cast<double>(e.area);
        GIANT_CHECK(std::isfinite(e.at.x) && std::isfinite(e.spread) && std::fabs(length(e.out) - 1.0f) < 1e-3f);
    }
    std::printf("  100,000 seams in %.1f ms: %zu told, %.0f m2 of them, %llu lost\n", ms, told.events().size(), area,
                static_cast<unsigned long long>(told.lost()));
    GIANT_CHECK(told.events().size() == BreakEvents::k_most);
    GIANT_CHECK(area == 100000.0 && told.lost() == 0 && (!giant::test::k_timed || ms < 200.0));
}
