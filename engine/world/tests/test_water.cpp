// Lakes, rivers and the sea (world/water.h): checks, where water is, and
// saving them with the scene and the world.
#include "giant/world/water.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>

using namespace giant;
using namespace giant::world;

namespace {

Water lake(const char* name, float level) {
    Water w;
    w.name = name;
    w.kind = WaterKind::lake;
    w.level = level;
    // An L: the corner at (10, 10) is dry.
    w.outline = {{0.0, 0.0}, {20.0, 0.0}, {20.0, 5.0}, {5.0, 5.0}, {5.0, 20.0}, {0.0, 20.0}};
    return w;
}

Water river() {
    Water w;
    w.name = "river";
    w.kind = WaterKind::river;
    w.flow = 2.0f;
    w.path = {{0.0, 100.0, 10.0f, 5.0f}, {100.0, 100.0, 30.0f, 3.0f}};
    return w;
}

} // namespace

GIANT_TEST("water: a lake is inside its shore, a river along its path, the sea everywhere; the highest wins") {
    std::vector<Water> waters{lake("pond", 2.0f), river()};
    auto h = water_at(waters, 2.0, 15.0);
    GIANT_CHECK(h && h->water->name == "pond" && h->level == 2.0f);
    GIANT_CHECK(!water_at(waters, 10.0, 10.0)); // the L's dry corner
    GIANT_CHECK(!water_at(waters, -1.0, 2.0));
    // The river: level and width taken along it, flowing from the first point.
    h = water_at(waters, 50.0, 108.0); // half way: 20 m wide, so 10 m each side
    GIANT_CHECK(h && h->water->name == "river" && std::fabs(h->level - 4.0f) < 1e-4f && std::fabs(h->width - 20.0f) < 1e-4f);
    GIANT_CHECK(std::fabs(h->flow_x - 2.0f) < 1e-5f && h->flow_z == 0.0f);
    GIANT_CHECK(!water_at(waters, 50.0, 111.0));
    GIANT_CHECK(water_at(waters, 99.0, 114.0)); // wide at its end
    GIANT_CHECK(!water_at(waters, 1.0, 106.0)); // narrow at its start
    // Its ends cut square across, as it is drawn: none past its first or last point, even within its width.
    GIANT_CHECK(water_at(waters, 0.5, 100.0) && !water_at(waters, -2.0, 100.0) && !water_at(waters, -0.1, 103.0));
    GIANT_CHECK(water_at(waters, 99.5, 110.0) && !water_at(waters, 102.0, 100.0) && !water_at(waters, 100.5, 110.0));
    // Where it narrows at a point inside it, past the point it is as narrow as the stretch beyond (as
    // drawn), not the wide stretch's width rounded on past the point; outside a bend, the wedge between
    // the two stretches is water.
    Water narrows = river();
    narrows.path = {{0.0, 0.0, 10.0f, 5.0f}, {50.0, 0.0, 10.0f, 5.0f}, {52.0, 0.0, 2.0f, 5.0f}, {100.0, 0.0, 2.0f, 5.0f}};
    const std::vector<Water> n{narrows};
    GIANT_CHECK(water_at(n, 49.0, 4.5) && !water_at(n, 53.0, 3.5) && water_at(n, 53.0, 0.5));
    Water bend = river();
    bend.path = {{0.0, 0.0, 10.0f, 5.0f}, {50.0, 0.0, 10.0f, 5.0f}, {50.0, 50.0, 10.0f, 5.0f}};
    const std::vector<Water> b{bend};
    GIANT_CHECK(water_at(b, 52.0, -2.0) && water_at(b, 53.0, 3.0) && !water_at(b, 56.0, -4.0));
    // The sea is everywhere; a lake over it still wins where it is higher.
    Water sea;
    sea.name = "sea";
    sea.kind = WaterKind::sea;
    sea.level = 0.0f;
    waters.push_back(sea);
    GIANT_CHECK(water_at(waters, 10.0, 10.0)->water->name == "sea");
    GIANT_CHECK(water_at(waters, 2.0, 15.0)->water->name == "pond");
    waters[2].level = 9.0f;
    GIANT_CHECK(water_at(waters, 2.0, 15.0)->water->name == "sea");
    // Hidden water is not there.
    waters[2].visible = false;
    waters[0].visible = false;
    GIANT_CHECK(!water_at(waters, 2.0, 15.0));
    double x0, z0, x1, z1;
    GIANT_CHECK(water_bounds(waters[1], x0, z0, x1, z1) && x0 == -5.0 && x1 == 115.0 && z0 == 85.0 && z1 == 115.0);
    GIANT_CHECK(!water_bounds(sea, x0, z0, x1, z1));
    // A river without width (unchecked data) holds no water.
    Water thin = river();
    thin.path[0].width = 0.0f;
    thin.path[1].width = 0.0f;
    GIANT_CHECK(!water_at(std::span<const Water>(&thin, 1), 50.0, 100.0));
}

GIANT_TEST("water: bodies out of their limits are refused") {
    GIANT_CHECK(!check_water(lake("a", 1.0f)));
    GIANT_CHECK(!check_water(river()));
    Water w = lake("a", 1.0f);
    w.outline.resize(2);
    GIANT_CHECK(check_water(w).has_value());
    w = lake("a", std::nanf(""));
    GIANT_CHECK(check_water(w).has_value());
    w = lake("", 1.0f);
    GIANT_CHECK(check_water(w).has_value());
    w = lake("a", 1.0f);
    w.absorption = {0.1f, 11.0f, 0.1f};
    GIANT_CHECK(check_water(w).has_value());
    w = lake("a", 1.0f);
    w.path = river().path; // a lake has no path
    GIANT_CHECK(check_water(w).has_value());
    w = river();
    w.path[1].width = 0.1f;
    GIANT_CHECK(check_water(w).has_value());
    w = river();
    w.path[1] = w.path[0]; // the same point twice
    GIANT_CHECK(check_water(w).has_value());
    w = river();
    w.flow = 30.0f;
    GIANT_CHECK(check_water(w).has_value());
    w = lake("a", 1.0f);
    w.outline[0].x = 1e9;
    GIANT_CHECK(check_water(w).has_value());
    Water sea;
    sea.name = "sea";
    sea.kind = WaterKind::sea;
    GIANT_CHECK(!check_water(sea));
    sea.outline = lake("a", 0.0f).outline;
    GIANT_CHECK(check_water(sea).has_value());
}

GIANT_TEST("water: placed as far out as the world reaches, refused past it") {
    // (Water once stopped at 10,000 km while entities, ground and the player's start went on to
    // k_world_reach: a world out there had no lakes. One reach for everything.)
    for (const double out : {9.0e6, 3.0e7, 9.0e7, k_world_reach - 100.0}) {
        Water w = lake("a", 1.0f);
        for (WaterPoint& p : w.outline) p.x += out, p.z -= out;
        GIANT_CHECK(!check_water(w));
        Water r = river();
        for (RiverPoint& p : r.path) p.x -= out, p.z += out;
        GIANT_CHECK(!check_water(r));
    }
    Water w = lake("a", 1.0f);
    for (WaterPoint& p : w.outline) p.x += k_world_reach + 1.0;
    GIANT_CHECK(check_water(w).has_value());
    w = lake("pond", 0.0f);
    for (const float bad : {-0.1f, 1.1f, std::nanf("")}) {
        w.lilies = bad;
        GIANT_CHECK(check_water(w).has_value());
        w.lilies = 0.0f;
        w.plankton = bad;
        GIANT_CHECK(check_water(w).has_value());
        w.plankton = 0.0f;
        w.fish = bad;
        GIANT_CHECK(check_water(w).has_value());
        w.fish = 0.5f;
        w.tide = bad > 1.0f ? 20.5f : bad;
        GIANT_CHECK(check_water(w).has_value());
        w.tide = 0.0f;
    }
    for (const float litter : {0.0f, 1.0f}) {
        w.litter = litter;
        GIANT_CHECK(!check_water(w).has_value());
    }
    for (const float litter : {-0.1f, 1.1f, std::nanf("")}) {
        w.litter = litter;
        GIANT_CHECK(check_water(w).has_value());
    }
}

GIANT_TEST("water: saved and loaded with the scene and the world, refused when bad or named twice") {
    Scene scene;
    scene.water = {lake("pond", 2.5f), river()};
    scene.water[0].color = {0.1f, 0.2f, 0.3f};
    scene.water[0].flow = 3.0f;  // (kept by a lake: a river again would take it)
    scene.water[1].level = 5.0f; // (kept by a river)
    scene.water[0].visible = false;
    Water sea;
    sea.name = "sea";
    sea.kind = WaterKind::sea;
    sea.level = -1.0f;
    sea.waves = 3.0f;
    scene.water.push_back(sea);
    scene.water[1].litter = 0.75f;
    scene.water[0].lilies = 0.5f;
    scene.water[2].plankton = 0.25f;
    scene.water[2].tide = 3.0f;
    scene.water[1].fish = 1.0f;
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.water == scene.water);
    {   // A scene from before there was litter: the usual amount.
        std::string old = save_scene(scene);
        for (usize at; (at = old.find("\"litter\"")) != std::string::npos;) {
            const usize comma = old.rfind(',', at), end = old.find_first_of(",}", at);
            old.erase(comma, end - comma);
        }
        Scene before;
        GIANT_CHECK(!load_scene(old, before).has_value() && before.water.size() == 3 && before.water[1].litter == Water{}.litter);
    }
    WorldIndex index;
    index.water = scene.water;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(index), back).has_value());
    GIANT_CHECK(back.water == scene.water);
    // Bad: two of a name.
    scene.water.push_back(lake("pond", 1.0f));
    GIANT_CHECK(load_scene(save_scene(scene), loaded).has_value());
    // Text with one sea named "w", changed: an unknown kind, a river
    // without a path, a misspelt key.
    Scene one;
    Water w = sea;
    w.name = "w";
    one.water = {w};
    const std::string text = save_scene(one);
    const auto changed = [&](const std::string& from, const std::string& to) {
        std::string t = text;
        const usize at = t.find(from);
        GIANT_CHECK(at != std::string::npos);
        if (at != std::string::npos) t.replace(at, from.size(), to);
        return t;
    };
    GIANT_CHECK(!load_scene(text, loaded).has_value() && loaded.water.size() == 1);
    GIANT_CHECK(load_scene(changed("\"sea\"", "\"pool\""), loaded).has_value());
    GIANT_CHECK(load_scene(changed("\"sea\"", "\"river\""), loaded).has_value());
    GIANT_CHECK(load_scene(changed("\"level\"", "\"levle\""), loaded).has_value());
    // A river point missing a key is refused, not read as 0.
    Scene flowing;
    flowing.water = {river()};
    std::string t = save_scene(flowing);
    const usize width = t.find("\"width\"");
    GIANT_CHECK(width != std::string::npos && !load_scene(t, loaded).has_value());
    if (width != std::string::npos) t.replace(width, 7, "\"wodth\"");
    GIANT_CHECK(load_scene(t, loaded).has_value());
}

GIANT_TEST("water: the sea's swell grows with the wind and keeps its waves in shape") {
    const Swell calm = sea_swell(Vec3{0.0f, 0.0f, 0.0f});
    const Swell breeze = sea_swell(Vec3{6.0f, 0.0f, 0.0f});
    const Swell gale = sea_swell(Vec3{0.0f, 3.0f, -20.0f});
    // Higher and longer the stronger; a calm keeps a low swell.
    GIANT_CHECK(swell_most(calm) > 0.1f && swell_most(calm) < 0.5f);
    GIANT_CHECK(swell_most(breeze) > swell_most(calm));
    GIANT_CHECK(swell_most(gale) > swell_most(breeze) && swell_most(gale) < 4.0f);
    GIANT_CHECK(gale.waves[0].k < breeze.waves[0].k);
    // The main wave runs with the wind (level: its up part is not the sea's).
    GIANT_CHECK(std::fabs(gale.waves[0].dir_x) < 1e-5f && gale.waves[0].dir_z < -0.999f);
    for (const Swell* s : {&calm, &breeze, &gale}) {
        for (u32 i = 0; i < k_swell_waves; ++i) {
            const SwellWave& w = s->waves[i];
            if (i >= k_swell_set) {
                GIANT_CHECK(w.amplitude == 0.0f); // (the fading set's: none)
                continue;
            }
            GIANT_CHECK(w.k > 0.0f && w.amplitude > 0.0f && w.amplitude * w.k <= 0.1201f);
            GIANT_CHECK(std::fabs(w.dir_x * w.dir_x + w.dir_z * w.dir_z - 1.0f) < 1e-5f);
        }
    }
    // Bad wind: as a calm.
    GIANT_CHECK(sea_swell(Vec3{std::nanf(""), 0.0f, 0.0f}) == calm);
}

GIANT_TEST("water: the swell rises and falls as its sines say, exact far out and late on") {
    const Swell s = sea_swell(Vec3{10.0f, 0.0f, 4.0f});
    const double most = swell_most(s);
    double low = 1e9;
    double high = -1e9;
    for (int i = 0; i < 400; ++i) {
        const double h = swell_height(s, 13.0 * i, -7.0 * i, 0.37 * i);
        GIANT_CHECK(std::fabs(h) <= most + 1e-9);
        low = std::min(low, h);
        high = std::max(high, h);
    }
    GIANT_CHECK(high > 0.3 * most && low < -0.3 * most);
    // One wave alone: its sine, moving at deep water's speed.
    Swell one;
    one.waves[0] = {1.0f, 0.0f, 0.1f, 2.0f, 0.5f};
    const double k = 0.1f; // (as held)
    const double c = std::sqrt(k_swell_gravity * k) / k; // m/s
    GIANT_CHECK(std::fabs(swell_height(one, 3.0, 9.0, 0.0) - 2.0 * std::sin(0.1f * 3.0 + 0.5f)) < 1e-6);
    GIANT_CHECK(std::fabs(swell_height(one, 3.0 + c * 4.0, 0.0, 4.0) - swell_height(one, 3.0, 0.0, 0.0)) < 1e-6);
    // Far out and late on: still exact (doubles).
    GIANT_CHECK(std::fabs(swell_height(one, 5.0e6 + c * 1.0e5, 0.0, 1.0e5) - swell_height(one, 5.0e6, 0.0, 0.0)) < 1e-4);
    // Its slope: the height's rise, by differences.
    const SwellHere here = swell_at(s, 40.0, -25.0, 3.0);
    const double dx = (swell_height(s, 40.001, -25.0, 3.0) - swell_height(s, 39.999, -25.0, 3.0)) / 0.002;
    const double dz = (swell_height(s, 40.0, -24.999, 3.0) - swell_height(s, 40.0, -25.001, 3.0)) / 0.002;
    GIANT_CHECK(std::fabs(here.slope_x - dx) < 1e-5 && std::fabs(here.slope_z - dz) < 1e-5);
    GIANT_CHECK(here.height == swell_height(s, 40.0, -25.0, 3.0));
    // A wave with a bad number or no direction is not there.
    Swell bad = one;
    bad.waves[1] = {std::nanf(""), 0.0f, 0.1f, 1.0f, 0.0f};
    bad.waves[2] = {0.0f, 0.0f, 0.1f, 1.0f, 0.0f};
    bad.waves[3] = {1.0f, 0.0f, 0.1f, 1.0f, std::nanf("")};
    GIANT_CHECK(swell_most(bad) == 2.0f && swell_height(bad, 3.0, 9.0, 0.0) == swell_height(one, 3.0, 9.0, 0.0));
    // Not a number: 0. A sea's waves scale it, a bad one none.
    GIANT_CHECK(swell_height(s, std::nan(""), 0.0, 0.0) == 0.0);
    Water sea;
    sea.kind = WaterKind::sea;
    sea.waves = 2.5f;
    GIANT_CHECK(swell_scale(sea) == 2.5f);
    sea.waves = std::nanf("");
    GIANT_CHECK(swell_scale(sea) == 0.0f);
}

GIANT_TEST("water: surf only runs in where the wind has room (a narrow lake's shores have none)") {
    // A 13 m wide strip 600 m long (a river's basin filled): fetch about twice its width, no surf.
    Water strip;
    strip.outline = {{0.0, 0.0}, {600.0, 0.0}, {600.0, 13.0}, {0.0, 13.0}};
    GIANT_CHECK(std::fabs(water_fetch(strip) - 4.0 * 600.0 * 13.0 / 1226.0) < 1e-9);
    GIANT_CHECK(surf_share(strip) == 0.0f);
    // A round lake: its width (either winding).
    Water round;
    for (int i = 0; i < 256; ++i) {
        const double a = 6.283185307179586 * i / 256.0;
        round.outline.push_back({100.0 * std::cos(a), 100.0 * std::sin(a)});
    }
    GIANT_CHECK(std::fabs(water_fetch(round) - 200.0) < 0.1);
    std::reverse(round.outline.begin(), round.outline.end());
    GIANT_CHECK(std::fabs(water_fetch(round) - 200.0) < 0.1);
    const float some = surf_share(round);
    GIANT_CHECK(some > 0.4f && some < 0.7f); // (sqrt 200 between sqrt 40 and sqrt 400)
    // Wider: more, all of it from k_surf_fetch_full; the sea all of it.
    for (WaterPoint& p : round.outline) {
        p.x *= 3.0;
        p.z *= 3.0;
    }
    GIANT_CHECK(surf_share(round) == 1.0f);
    Water sea;
    sea.kind = WaterKind::sea;
    GIANT_CHECK(surf_share(sea) == 1.0f);
    // A river: twice its mean width (its running water keeps surf off anyway).
    Water river;
    river.kind = WaterKind::river;
    river.path = {{0.0, 0.0, 10.0f, 1.0f}, {50.0, 0.0, 30.0f, 1.0f}, {90.0, 0.0, std::nanf(""), 1.0f}};
    GIANT_CHECK(water_fetch(river) == 40.0 && surf_share(river) == 0.0f);
    // Nothing or a bad outline: none.
    Water bad;
    GIANT_CHECK(surf_share(bad) == 0.0f);
    bad.outline = {{0.0, 0.0}, {std::nan(""), 1.0}, {1.0, 1.0}};
    GIANT_CHECK(surf_share(bad) == 0.0f);
}

GIANT_TEST("water: waves die away over the shallows") {
    GIANT_CHECK(shoal_share(-1.0f, 1.0f) == 0.0f && shoal_share(0.0f, 1.0f) == 0.0f && shoal_share(2.5f, 1.0f) == 1.0f && shoal_share(1.0e6f, 1.0f) == 1.0f);
    GIANT_CHECK(shoal_share(std::nanf(""), 1.0f) == 0.0f && shoal_share(5.0f, 4.0f) < 0.7f && std::isfinite(shoal_share(1.0f, 0.0f)));
    float before = 0.0f;
    for (float depth = 0.0f; depth < 1.5f; depth += 0.05f) {
        const float now = shoal_share(depth, 1.0f);
        GIANT_CHECK(now >= before && now - before < 0.06f);
        before = now;
    }
    GIANT_CHECK(before > 0.6f && before < 1.1f);
}

GIANT_TEST("water: the swell follows a changing wind without its waves jumping") {
    SwellTrack track;
    const double dt = 1.0 / 60.0;
    // An hour in, far from the origin, the wind easing from 5 to 12 m/s
    // over a minute and turning 90 degrees over the next.
    const double x = 3.0e5, z = -2.0e5;
    double t = 3600.0;
    track.update({5.0f, 0.0f, 0.0f}, t);
    double last = swell_height(track.swell(), x, z, t);
    double most_step = 0.0;
    bool faded = false;
    for (int i = 0; i < 60 * 150; ++i) {
        t += dt;
        const double s = std::min(i * dt / 60.0, 1.0);
        const double turn = std::clamp((i * dt - 60.0) / 60.0, 0.0, 1.0) * 1.5707963;
        const float speed = static_cast<float>(5.0 + 7.0 * s);
        track.update({speed * static_cast<float>(std::cos(turn)), 0.0f, speed * static_cast<float>(std::sin(turn))}, t);
        const double h = swell_height(track.swell(), x, z, t);
        most_step = std::max(most_step, std::fabs(h - last));
        last = h;
        for (u32 w = k_swell_set; w < k_swell_waves; ++w) faded |= track.swell().waves[w].amplitude > 0.0f;
    }
    // At most what the waves' own motion gives a frame (a 2 m sea's: a few cm).
    GIANT_CHECK(most_step < 0.08);
    GIANT_CHECK(faded);
    // In the end: the new wind's swell, the old one gone.
    const Swell end = sea_swell({0.0f, 0.0f, 12.0f});
    track.update({0.0f, 0.0f, 12.0f}, t + 100.0);
    GIANT_CHECK(std::fabs(swell_most(track.swell()) - swell_most(end)) < 0.05f);
    GIANT_CHECK(track.swell().waves[0].dir_z > 0.9f);
}

GIANT_TEST("water: a sudden change of wind eases the swell in, no step") {
    SwellTrack track;
    double t = 500.0;
    track.update({4.0f, 0.0f, 0.0f}, t);
    double last = swell_height(track.swell(), 120.0, 40.0, t);
    double most_step = 0.0;
    for (int i = 0; i < 60 * 60; ++i) {
        t += 1.0 / 60.0;
        track.update({6.8f, 0.0f, 0.0f}, t); // (a step in speed, the waves' length held at 40 m)
        const double h = swell_height(track.swell(), 120.0, 40.0, t);
        most_step = std::max(most_step, std::fabs(h - last));
        last = h;
    }
    GIANT_CHECK(most_step < 0.05);
    // A minute on: nearly the new wind's height.
    GIANT_CHECK(std::fabs(swell_most(track.swell()) - swell_most(sea_swell({6.8f, 0.0f, 0.0f}))) < 0.02f);
}

GIANT_TEST("water: a lake's row of crossings says what the lake says of each place on it, to the bit") {
    // (Shores of all kinds, some crossing themselves, points on the rows and the places themselves.)
    u32 seed = 7;
    const auto next = [&]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 16777216.0;
    };
    std::vector<double> row;
    u32 in = 0, out = 0;
    for (u32 shape = 0; shape < 200; ++shape) {
        Water lake;
        lake.name = "l";
        lake.kind = WaterKind::lake;
        lake.level = 3.0f;
        const u32 points = 3 + static_cast<u32>(next() * 30.0);
        for (u32 p = 0; p < points; ++p) {
            // (Every third on a half metre: the rows' own heights and the places' own x.)
            double x = next() * 40.0 - 20.0, z = next() * 40.0 - 20.0;
            if (p % 3 == 0) x = std::floor(x) + 0.5, z = std::floor(z) + 0.5;
            lake.outline.push_back({x, z});
        }
        for (double z = -21.5; z < 22.0; z += 1.0) {
            lake_row(lake, z, row);
            GIANT_CHECK(std::is_sorted(row.begin(), row.end()));
            for (double x = -21.5; x < 22.0; x += 1.0) {
                const auto past = static_cast<usize>(row.end() - std::upper_bound(row.begin(), row.end(), x));
                double nearness = 0.0;
                const bool here = water_part_at(lake, 0, x, z, nearness).has_value();
                GIANT_CHECK(here == ((past & 1u) != 0));
                ++(here ? in : out);
            }
        }
    }
    GIANT_CHECK(in > 10000 && out > 10000);
    Water river;
    river.kind = WaterKind::river;
    river.path = {{0.0, 0.0, 4.0f, 1.0f}, {10.0, 0.0, 4.0f, 1.0f}};
    row.assign(3, 1.0);
    lake_row(river, 0.0, row);
    GIANT_CHECK(row.empty());
    Water hidden;
    hidden.kind = WaterKind::lake;
    hidden.outline = {{0.0, 0.0}, {10.0, 0.0}, {0.0, 10.0}};
    hidden.visible = false;
    lake_row(hidden, 1.0, row);
    GIANT_CHECK(row.empty());
}

GIANT_TEST("water: ice puts the swell down, evenly as it closes, and up again as it goes") {
    const auto grown = [](float ice) {
        SwellTrack track;
        track.update({14.0f, 0.0f, 0.0f}, 0.0, ice);
        return swell_most(track.swell());
    };
    const float open = grown(0.0f);
    GIANT_CHECK(std::fabs(open - swell_most(sea_swell({14.0f, 0.0f, 0.0f}))) < 1e-5f);
    float last = open;
    for (int i = 1; i <= 20; ++i) {
        const float now = grown(static_cast<float>(i) / 20.0f);
        GIANT_CHECK(now < last);
        last = now;
    }
    GIANT_CHECK(last < 0.06f * open && last > 0.0f);
    GIANT_CHECK(grown(std::nanf("")) == open && grown(7.0f) == last);
    // Freezing and thawing while it runs: no step.
    SwellTrack track;
    double most_step = 0.0;
    double was = 0.0;
    for (int i = 0; i < 60 * 120; ++i) {
        const double t = i / 60.0;
        const float ice = static_cast<float>(0.5 - 0.5 * std::cos(t / 120.0 * 6.2831853));
        track.update({14.0f, 0.0f, 0.0f}, t, ice);
        const double h = swell_height(track.swell(), 100.0, 50.0, t);
        if (i > 0) most_step = std::max(most_step, std::fabs(h - was));
        was = h;
    }
    GIANT_CHECK(most_step < 0.08);
}
