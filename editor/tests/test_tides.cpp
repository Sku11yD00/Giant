// The tide by the scene's clock (tides.h, world::tide_share), and what goes with it.
#include "../src/tides.h"
#include "../src/water_meshes.h"
#include "giant/core/jobs.h"
#include "giant/sim/physics.h"
#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {

std::vector<world::Water> coast(float tide) {
    std::vector<world::Water> water(3);
    water[0].name = "river";
    water[0].kind = world::WaterKind::river;
    water[0].path = {{-200.0, 0.0, 8.0f, 20.0f}, {-60.0, 0.0, 10.0f, 6.0f}, {0.0, 0.0, 12.0f, 5.0f}};
    water[1].name = "sea";
    water[1].kind = world::WaterKind::sea;
    water[1].level = 5.0f;
    water[1].waves = 0.0f;
    water[1].tide = tide;
    water[2].name = "lake";
    water[2].level = 6.0f;
    water[2].outline = {{-300, 50}, {-250, 50}, {-250, 100}, {-300, 100}};
    return water;
}

world::Clock at(i32 day, double hours) {
    world::Clock c;
    c.on = true;
    c.day = day;
    c.hours = hours;
    return c;
}

} // namespace

GIANT_TEST("tides: high twice a day, later each day; most at a new and full moon; whole across midnight and the year's end") {
    double most_spring = 0.0, most_neap = 0.0;
    int highs = 0;
    double before = world::tide_share(at(1, 0.0)), rose = 0.0, last_high = -1.0, apart = 0.0;
    for (int i = 1; i < 30 * 240; ++i) {
        const double h = i * 0.1;
        const double now = world::tide_share(at(1 + static_cast<i32>(h / 24.0), std::fmod(h, 24.0)));
        GIANT_CHECK(std::fabs(now) <= 1.0 && std::fabs(now - before) < 0.06);
        if (rose > 0.0 && now < before) {
            ++highs;
            if (last_high >= 0.0) apart += h - last_high;
            last_high = h;
        }
        if (now != before) rose = now - before;
        before = now;
        const double day = h / 24.0;
        if (day > 0.0 && day < 1.0) most_spring = std::max(most_spring, now);
        if (day > 7.0 && day < 8.0) most_neap = std::max(most_neap, now);
    }
    std::printf("    %d high waters in 30 days, %.2f h apart; spring %.2f, neap %.2f\n", highs, apart / (highs - 1), most_spring, most_neap);
    GIANT_CHECK(highs >= 57 && highs <= 59 && std::fabs(apart / (highs - 1) - 12.42) < 0.05);
    GIANT_CHECK(most_spring > 0.95 && most_neap > 0.3 && most_neap < 0.55);
    GIANT_CHECK(std::fabs(world::tide_share(at(365, 24.0)) - world::tide_share(at(1, 0.0))) < 1e-6);
    world::Clock off = at(1, 0.0);
    off.on = false;
    GIANT_CHECK(world::tide_share(off) == 0.0);
}

GIANT_TEST("tides: the sea and a river's mouth go with it, a lake and the river's top do not; it runs in, it never jumps") {
    const std::vector<world::Water> water = coast(3.0f);
    Tides tides;
    tides.update(water, at(1, 0.0), 1.0 / 60.0);
    GIANT_CHECK(std::fabs(tides.metres() - 1.5) < 1e-6);
    auto now = tides.now(water);
    GIANT_CHECK(now.size() == 3 && now[1].level == 6.5f && now[2].level == 6.0f && now[0].path[2].level == 6.5f && now[0].path[0].level == 20.0f);
    GIANT_CHECK(water[1].level == 5.0f);
    // Low water: the time set by hand, it runs out at half a metre a second.
    for (int i = 0; i < 60; ++i) tides.update(water, at(1, 6.2), 1.0 / 60.0);
    GIANT_CHECK(std::fabs(tides.metres() - 1.0) < 1e-6);
    for (int i = 0; i < 400; ++i) tides.update(water, at(1, 6.2), 1.0 / 60.0);
    GIANT_CHECK(tides.metres() < -1.4 && tides.left_wet() > 0.5 && tides.left_wet() <= Tides::k_most_left);
    now = tides.now(water);
    GIANT_CHECK(now[1].level < 3.6f && now[0].path[2].level == now[1].level && now[0].path[1].level < 5.2f && now[0].path[1].level > now[0].path[2].level);
    GIANT_CHECK(std::fabs(static_cast<double>(tides.steps(water)[1].level) - (5.0 + tides.stepped())) < 1e-5);
    // Hours on the flats have dried.
    for (int i = 0; i < 60; ++i) tides.update(water, at(1, 6.2 + i * 0.1), 1.0);
    GIANT_CHECK(tides.left_wet() < 0.01);
    // None without a clock or a sea with one; bad numbers break nothing.
    tides.update(water, {}, 1.0, 9);
    GIANT_CHECK(tides.metres() == 0.0 && tides.now(water).data() == water.data());
    tides.update(coast(0.0f), at(1, 0.0), 1.0);
    GIANT_CHECK(tides.metres() == 0.0);
    world::Clock bad = at(1, std::numeric_limits<double>::quiet_NaN());
    tides.update(water, bad, std::numeric_limits<double>::quiet_NaN());
    tides.update(water, at(1, 0.0), std::numeric_limits<double>::infinity());
    GIANT_CHECK(std::isfinite(tides.metres()) && std::isfinite(tides.left_wet()));
    // A surface always falls to the sea, whatever the tide.
    for (double tide = -10.0; tide <= 10.0; tide += 0.5) {
        double last = -1e9;
        for (double y = 5.0; y < 60.0; y += 0.05) {
            const double v = world::tidal_level(y, 5.0, tide);
            GIANT_CHECK(v >= last - 1e-9 && v >= 5.0 + tide - 1e-9 && (tide > 0.0 || v <= y));
            last = v;
        }
    }
    GIANT_CHECK(world::high_water(water[1]) == 6.5f && world::high_water(water[2]) == 6.0f);
}

GIANT_TEST("tides: a river that runs out into a lake stays as it is, however near the sea's level") {
    std::vector<world::Water> water = coast(3.0f);
    GIANT_CHECK(world::tidal_river(water[0], water[1], water));
    const world::RiverPoint end = water[0].path.back();
    water[2].level = end.level + 0.5f;
    water[2].outline = {{end.x - 20.0, end.z - 20.0}, {end.x + 20.0, end.z - 20.0}, {end.x + 20.0, end.z + 20.0}, {end.x - 20.0, end.z + 20.0}};
    GIANT_CHECK(!world::tidal_river(water[0], water[1], water));
    water[2].visible = false;
    GIANT_CHECK(world::tidal_river(water[0], water[1], water));
}

GIANT_TEST("tides: physics' water stands as it is drawn; a crate left lying floats as it comes in and is set down as it goes") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    sim::BodyDesc floor;
    floor.position = {0.0, 4.5, 40.0};
    floor.parts.push_back({sim::BoxShape{{50.0f, 0.5f, 50.0f}}});
    physics.add(floor);
    const std::vector<world::Water> water = coast(4.0f);
    physics.set_water(water);
    sim::BodyDesc crate;
    crate.position = {10.0, 5.31, 40.0};
    crate.motion = sim::Motion::dynamic;
    crate.mass = 86.0f;
    crate.parts.push_back({sim::BoxShape{{0.3f, 0.3f, 0.3f}}});
    const sim::BodyId id = physics.add(crate);
    // Another sunk deep: it sleeps on however the tide goes.
    floor.position = {30.0, -20.5, 200.0};
    physics.add(floor);
    crate.position = {30.0, -19.69, 200.0};
    crate.mass = 900.0f;
    const sim::BodyId sunk = physics.add(crate);
    physics.set_tide(-2.0);
    for (int i = 0; i < 240; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(std::fabs(physics.state(id)->position.y - 5.3) < 0.03);
    GIANT_CHECK(physics.water_at(10.0, 40.0)->level == 3.0f && physics.water_at(-275.0, 75.0)->level == 6.0f);
    GIANT_CHECK(std::fabs(physics.water_at(-0.5, 0.0)->level - 3.0f) < 0.05f && physics.water_at(-190.0, 0.0)->level > 18.9f);
    double highest = 0.0;
    for (int i = 0; i < 1200; ++i) {
        physics.set_tide(-2.0 + 4.0 * std::min(i / 900.0, 1.0));
        physics.step(1.0 / 60.0);
        highest = std::max(highest, physics.state(id)->position.y);
        GIANT_CHECK(!physics.state(sunk)->active);
    }
    GIANT_CHECK(highest > 6.8 && std::fabs(physics.water_at(-0.5, 0.0)->level - 7.0f) < 0.05f);
    for (int i = 0; i < 1500; ++i) {
        physics.set_tide(2.0 - 4.0 * std::min(i / 900.0, 1.0));
        physics.step(1.0 / 60.0);
    }
    std::printf("    the crate rode up to %.2f, set down at %.2f\n", highest, physics.state(id)->position.y);
    GIANT_CHECK(std::fabs(physics.state(id)->position.y - 5.3) < 0.03);
    physics.set_tide(std::numeric_limits<double>::quiet_NaN());
    GIANT_CHECK(physics.tide() == 0.0);
}

GIANT_TEST("tides: the river that meets the sea is drawn with it, others are not") {
    WaterMeshes m;
    m.update(coast(2.0f));
    GIANT_CHECK(m.looks().size() == 3 && m.looks()[0].tidal && m.looks()[0].level == 5.0 && m.looks()[1].tidal && !m.looks()[2].tidal);
    m.update(coast(0.0f));
    GIANT_CHECK(!m.looks()[0].tidal && !m.looks()[1].tidal);
}
