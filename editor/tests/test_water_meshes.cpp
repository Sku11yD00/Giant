// The scene's water as the renderer's triangles (water plan W2c): lakes cut
// by ear clipping, rivers as strips, the sea as rings round the camera;
// made again only when the water changes.
#include "../src/water_meshes.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

using namespace giant;
using namespace giant::editor;

namespace {

double area(std::span<const world::WaterPoint> p, std::span<const u32> tris) {
    double sum = 0.0;
    for (usize i = 0; i + 2 < tris.size(); i += 3) {
        const world::WaterPoint& a = p[tris[i]];
        const world::WaterPoint& b = p[tris[i + 1]];
        const world::WaterPoint& c = p[tris[i + 2]];
        sum += std::fabs((b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x)) * 0.5;
    }
    return sum;
}

world::Water lake(std::vector<world::WaterPoint> outline, float level = 2.0f) {
    world::Water w;
    w.name = "lake";
    w.kind = world::WaterKind::lake;
    w.level = level;
    w.outline = std::move(outline);
    return w;
}

} // namespace

GIANT_TEST("water meshes: shores of either winding cut whole, concave ones too; crossed ones counted") {
    bool whole = false;
    // A square, clockwise and counter-clockwise: two triangles, its area.
    std::vector<world::WaterPoint> sq{{0, 0}, {10, 0}, {10, 10}, {0, 10}};
    std::vector<u32> t = clip_ears(sq, whole);
    GIANT_CHECK(whole && t.size() == 6 && std::fabs(area(sq, t) - 100.0) < 1e-9);
    std::vector<world::WaterPoint> back(sq.rbegin(), sq.rend());
    t = clip_ears(back, whole);
    GIANT_CHECK(whole && t.size() == 6 && std::fabs(area(back, t) - 100.0) < 1e-9);
    // An L (a corner turning back): four triangles covering 75.
    std::vector<world::WaterPoint> ell{{0, 0}, {10, 0}, {10, 5}, {5, 5}, {5, 10}, {0, 10}};
    t = clip_ears(ell, whole);
    GIANT_CHECK(whole && t.size() == 12 && std::fabs(area(ell, t) - 75.0) < 1e-9);
    // A point in a straight line and one doubled: the area kept, the doubled one dropped.
    std::vector<world::WaterPoint> extra{{0, 0}, {5, 0}, {10, 0}, {10, 10}, {10, 10}, {0, 10}};
    t = clip_ears(extra, whole);
    GIANT_CHECK(whole && t.size() <= 9 && std::fabs(area(extra, t) - 100.0) < 1e-9); // (no sliver: a cut through the line point is fine)
    // Shores that cross themselves (a bow tie, one with area left over, a
    // figure eight, a star, one touching itself): none, not whole.
    const std::vector<std::vector<world::WaterPoint>> crossed{
        {{0, 0}, {10, 10}, {10, 0}, {0, 10}},
        {{0, 0}, {10, 10}, {10, 0}, {0, 12}},
        {{0, 0}, {4, 4}, {6, 2}, {4, 0}, {0, 4}},
        {{0, 10}, {6, -8}, {-9.5, 3}, {9.5, 3}, {-6, -8}},
        {{0, 0}, {10, 0}, {10, 10}, {5, 0}, {0, 10}}};
    for (const auto& c : crossed) {
        GIANT_CHECK(clip_ears(c, whole).empty() && !whole);
    }
    // Far from the origin (10,000 km out): a small square still whole.
    std::vector<world::WaterPoint> far{{9.9e6, 9.9e6}, {9.9e6 + 1, 9.9e6}, {9.9e6 + 1, 9.9e6 + 1}, {9.9e6, 9.9e6 + 1}};
    t = clip_ears(far, whole);
    GIANT_CHECK(whole && t.size() == 6 && std::fabs(area(far, t) - 1.0) < 1e-6);
    // Too few points, or none with area.
    std::vector<world::WaterPoint> line{{0, 0}, {5, 0}, {10, 0}};
    GIANT_CHECK(clip_ears(line, whole).empty() && !whole);
    GIANT_CHECK(clip_ears(std::span<const world::WaterPoint>{}, whole).empty() && !whole);
    // A big round shore (4096 points): whole, n - 2 triangles.
    std::vector<world::WaterPoint> round;
    for (u32 i = 0; i < 4096; ++i) {
        const double a = 6.283185307179586 * i / 4096.0;
        round.push_back({1000.0 * std::cos(a) + 3.0 * std::sin(a * 37.0), 1000.0 * std::sin(a)});
    }
    t = clip_ears(round, whole);
    GIANT_CHECK(whole && t.size() == (4096 - 2) * 3);
    // A spiral-like comb (many corners turning back): whole, its area kept.
    std::vector<world::WaterPoint> comb;
    for (u32 i = 0; i < 1000; ++i) {
        comb.push_back({i * 2.0, 0.0});
        comb.push_back({i * 2.0, 0.0 + 50.0});
        comb.push_back({i * 2.0 + 1.0, 50.0});
        comb.push_back({i * 2.0 + 1.0, 1.0});
    }
    comb.push_back({2000.0, 1.0});
    comb.push_back({2000.0, -1.0});
    comb.push_back({0.0, -1.0});
    comb.erase(comb.begin()); // starts at (0, 50)
    comb.insert(comb.begin(), {0.0, -1.0});
    comb.pop_back();
    t = clip_ears(comb, whole);
    double comb_area = 0.0;
    for (usize i = 0; i < comb.size(); ++i) {
        const auto& a = comb[i];
        const auto& b = comb[(i + 1) % comb.size()];
        comb_area += a.x * b.z - b.x * a.z;
    }
    GIANT_CHECK(whole && std::fabs(area(comb, t) - std::fabs(comb_area) * 0.5) < 1e-6 * std::fabs(comb_area));
}

GIANT_TEST("water meshes: lakes at their level, rivers as strips with their flow, hidden bodies left out") {
    WaterMeshes m;
    std::vector<world::Water> water;
    water.push_back(lake({{0, 0}, {10, 0}, {10, 10}, {0, 10}}, 3.0f));
    water.back().color = {0.1f, 0.2f, 0.3f};
    water.back().waves = 2.0f;
    world::Water river;
    river.name = "river";
    river.kind = world::WaterKind::river;
    river.flow = 2.0f;
    river.path = {{0.0, 100.0, 8.0f, 5.0f}, {50.0, 100.0, 12.0f, 4.0f}, {100.0, 100.0, 8.0f, 3.0f}};
    water.push_back(river);
    world::Water hidden = water[0];
    hidden.name = "hidden";
    hidden.visible = false;
    water.push_back(hidden);
    m.update(water);
    GIANT_CHECK(m.rebuilds() == 2 && m.broken_lakes() == 0); // the lake and the river (the hidden one is not cut)
    // The lake's still surface is a reflector for the renderer (water's, facing up, the
    // rectangle round its shore at its level); the river's and the hidden lake's are not.
    GIANT_CHECK(m.reflectors().size() == 1);
    if (m.reflectors().size() == 1) {
        const render::Reflector& r = m.reflectors()[0];
        GIANT_CHECK(r.water && r.center.x == 5.0 && r.center.y == 3.0 && r.center.z == 5.0);
        GIANT_CHECK(r.across.x == 5.0f && r.across.y == 0.0f && r.across.z == 0.0f);
        GIANT_CHECK(r.up.x == 0.0f && r.up.y == 0.0f && r.up.z == -5.0f);
    }
    GIANT_CHECK(m.looks().size() == 2 && m.looks()[0].color.y == 0.2f && m.looks()[0].waves == 2.0f);
    // Lowest first: the lake (3 m) then the river (to 5 m). The lake: 4
    // vertices, 2 triangles; the river: 4 corners and 2 triangles a stretch.
    GIANT_CHECK(m.vertices().size() == 4 + 8 && m.indices().size() == 6 + 12);
    for (usize i = 0; i < 4; ++i) GIANT_CHECK(m.vertices()[i].position.y == 3.0 && m.vertices()[i].look == 0);
    // Across the river at its middle point: 12 m wide, at its level, flowing +x at 2 m/s.
    const render::WaterVertex& l = m.vertices()[4 + 2];
    const render::WaterVertex& r = m.vertices()[4 + 3];
    GIANT_CHECK(std::fabs(l.position.x - 50.0) < 1e-9 && std::fabs(std::fabs(l.position.z - r.position.z) - 12.0) < 1e-6);
    GIANT_CHECK(l.position.y == 4.0 && l.look == 1 && std::fabs(l.flow_x - 2.0f) < 1e-6f && l.flow_z == 0.0f);
    // The next stretch starts there too; the slope there over both stretches (2 m down in 100 m, along +x).
    const render::WaterVertex& l2 = m.vertices()[4 + 4];
    GIANT_CHECK(l2.position.x == l.position.x && l2.position.z == l.position.z && l2.position.y == 4.0);
    GIANT_CHECK(std::fabs(l.slope_x - -0.02f) < 1e-6f && std::fabs(l.slope_z) < 1e-6f && l2.slope_x == l.slope_x);
    for (const u32 i : m.indices()) GIANT_CHECK(i < m.vertices().size());
    // The same water again: not made again; a colour changed: made again.
    const u64 version = m.version();
    m.update(water);
    GIANT_CHECK(m.rebuilds() == 2 && m.version() == version && version != 0); // (the voxel world's cue)
    // The lake's colour and level changed: put together again, not cut again.
    water[0].color.x = 0.5f;
    water[0].level = 3.5f;
    m.update(water);
    GIANT_CHECK(m.rebuilds() == 2 && m.looks()[0].color.x == 0.5f && m.vertices()[0].position.y == 3.5);
    GIANT_CHECK(m.version() != version);
    // Its shore moved: only the lake cut again.
    water[0].outline[2].x = 12.0;
    m.update(water);
    GIANT_CHECK(m.rebuilds() == 3);
    // A crossed shore: counted, not drawn.
    water[0].outline = {{0, 0}, {10, 10}, {10, 0}, {0, 12}};
    m.update(water);
    GIANT_CHECK(m.broken_lakes() == 1 && m.vertices().size() == 8 && m.indices().size() == 12);
    // No water: nothing.
    m.update({});
    GIANT_CHECK(m.vertices().empty() && m.indices().empty() && m.looks().empty());
}

GIANT_TEST("water meshes: a river keeps its width round a bend") {
    WaterMeshes m;
    world::Water river;
    river.name = "river";
    river.kind = world::WaterKind::river;
    river.path = {{0.0, 0.0, 10.0f, 1.0f}, {100.0, 0.0, 10.0f, 1.0f}, {100.0, 100.0, 10.0f, 1.0f}};
    m.update(std::vector<world::Water>{river});
    // At the right-angle bend the two edges are the stretches' own edges' corners.
    const render::WaterVertex& a = m.vertices()[2];
    const render::WaterVertex& b = m.vertices()[3];
    GIANT_CHECK(std::fabs(std::hypot(a.position.x - b.position.x, a.position.z - b.position.z) - 10.0 * std::sqrt(2.0)) < 1e-6);
    GIANT_CHECK(std::fabs(std::fabs(a.position.x - 100.0) - 5.0) < 1e-6 && std::fabs(std::fabs(a.position.z) - 5.0) < 1e-6);
}

GIANT_TEST("water meshes: seas handed to the renderer to draw, lowest first, with their looks; none cut") {
    WaterMeshes m;
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.level = 0.0f;
    world::Water deep = sea;
    deep.name = "deep";
    deep.level = -5.0f;
    std::vector<world::Water> water{lake({{0, 0}, {10, 0}, {10, 10}, {0, 10}}, 3.0f), sea, deep};
    m.update(water);
    // The seas are no triangles of the editor's: only the lake's, over them.
    GIANT_CHECK(m.vertices().size() == 4 && m.indices().size() == 6 && m.indices_under_seas() == 0);
    const auto seas = m.seas();
    GIANT_CHECK(seas.size() == 2);
    if (seas.size() == 2) {
        GIANT_CHECK(seas[0].level == -5.0 && seas[0].look == 2 && seas[1].level == 0.0 && seas[1].look == 1);
    }
    GIANT_CHECK(m.looks().size() == 3 && m.rebuilds() == 1); // (the lake; the seas are never cut)
    // A lake lower than the seas: drawn before them.
    water[0].level = -9.0f;
    m.update(water);
    GIANT_CHECK(m.indices_under_seas() == 6);
    water[0].level = 3.0f;
    // Hidden: not handed over.
    water[2].visible = false;
    m.update(water);
    GIANT_CHECK(m.seas().size() == 1 && m.seas()[0].level == 0.0);
    // A bad waves number: drawn still, as physics floats it.
    water[1].waves = std::nanf("");
    m.update(water);
    GIANT_CHECK(m.looks()[m.seas()[0].look].waves == 0.0f);
}

GIANT_TEST("water meshes: the camera's water is the highest over its place, with its look; none outside") {
    world::Water pond = lake({{0.0, 0.0}, {10.0, 0.0}, {10.0, 10.0}, {0.0, 10.0}}, 4.0f);
    pond.color = {0.1f, 0.2f, 0.3f};
    pond.waves = 2.5f;
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.level = 0.0f;
    const std::vector<world::Water> water{sea, pond};
    // In the pond (under or over it): the pond.
    for (const double y : {1.0, 5.9}) {
        const render::Underwater u = camera_water(water, {5.0, y, 5.0});
        GIANT_CHECK(u.on && u.level == 4.0 && u.look.color.y == 0.2f && u.look.waves == 2.5f);
    }
    // High over every surface: none (not looked for).
    GIANT_CHECK(!camera_water(water, {5.0, 6.5, 5.0}).on && camera_water(water, {5.0, 5.5, 5.0}).on);
    // Past it: the sea; with no sea, nothing; hidden, nothing.
    const render::Underwater out = camera_water(water, {50.0, -2.0, 5.0});
    GIANT_CHECK(out.on && out.level == 0.0 && out.swell);
    GIANT_CHECK(!camera_water(water, {5.0, 1.0, 5.0}).swell); // (a lake is flat)
    // Over the sea by more than the margin: looked for only within its
    // highest crest (the swell's most times its waves) and the margin.
    const std::vector<world::Water> open{sea};
    GIANT_CHECK(!camera_water(open, {50.0, 2.5, 5.0}).on);
    // A giant wave over a lake by the shore: the camera is in the sea; not where it stands lower than the lake.
    std::vector<world::Water> both{sea, pond};
    both[0].level = pond.level - 2.0f;
    const DVec3 in_lake{5.0, static_cast<double>(pond.level) - 0.5, 5.0};
    GIANT_CHECK(!camera_water(both, in_lake, 0.0f, 0.0).swell && camera_water(both, in_lake, 0.0f, 12.0).swell && !camera_water(both, in_lake, 0.0f, 1.0).swell);
    GIANT_CHECK(camera_water(both, in_lake, 0.0f, 12.0).level == static_cast<double>(both[0].level));
    GIANT_CHECK(camera_water(open, {50.0, 2.5, 5.0}, 1.0f).on);
    GIANT_CHECK(!camera_water(open, {50.0, 3.5, 5.0}, 1.0f).on);
    GIANT_CHECK(!camera_water(std::vector<world::Water>{pond}, {50.0, 1.0, 5.0}).on);
    pond.visible = false;
    GIANT_CHECK(!camera_water(std::vector<world::Water>{pond}, {5.0, 1.0, 5.0}).on);
}

GIANT_TEST("water meshes: below a fall its pool boils white where the sheet lands, thins over 1.5 times its drop, and trails foam far down the river") {
    // A recipe's fall: 12 m down in twelve 1 m steps (each 1 m along), then level for 200 m; 8 m wide.
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    r.path.push_back({0.0, 0.0, 8.0f, 30.0f});
    for (int k = 0; k <= 12; ++k) r.path.push_back({50.0 + k, 0.0, 8.0f, 30.0f - static_cast<float>(k)});
    r.path.push_back({63.0, 0.0, 8.0f, 18.0f}); // (the step just past the foot, as the recipe keeps)
    r.path.push_back({270.0, 0.0, 8.0f, 18.0f});
    const std::vector<WaterMeshes::FallSheet> sheets = WaterMeshes::fall_sheets(r, false);
    GIANT_CHECK(sheets.size() == 1);
    if (sheets.size() != 1) return;
    // Where its sheet lands: so far past its foot (62 m), and half its width on, all white.
    const double thrown = std::max(sheets[0].rows.back().along - 12.0, 0.0);
    const double boil = 62.0 + thrown + 4.0;
    WaterMeshes m;
    const std::vector<world::Water> water{r};
    m.update(water);
    const auto v = m.vertices();
    // The white at `x` down the level river, between the corners drawn either side of it.
    const auto white_at = [&](double x) {
        double below = 1e9, above = -1e9;
        float white_below = 0.0f, white_above = 0.0f;
        for (const render::WaterVertex& c : v) {
            if (c.fall_time >= 0.0f) continue;
            const double cx = c.position.x;
            if (cx >= 62.0 - 1e-6 && cx <= x && cx > above) { above = cx; white_above = c.rapids; }
            if (cx >= x && cx < below) { below = cx; white_below = c.rapids; }
        }
        if (!(below > above + 1e-6)) return white_above;
        return white_above + (white_below - white_above) * static_cast<float>((x - above) / (below - above));
    };
    GIANT_CHECK(thrown < 12.0);
    GIANT_CHECK(white_at(62.0) == 1.0f && white_at(boil - 0.01) == 1.0f);
    // Thinning to patches (0.45) over 18 m: half way there, half way between.
    GIANT_CHECK(std::fabs(white_at(boil + 9.0) - 0.725f) < 0.01f);
    GIANT_CHECK(std::fabs(white_at(boil + 18.0) - 0.45f) < 0.01f);
    // The patches carried on four times as far again, fewer and fewer; none past.
    GIANT_CHECK(std::fabs(white_at(boil + 18.0 + 36.0) - 0.225f) < 0.01f);
    GIANT_CHECK(white_at(boil + 18.0 + 71.0) > 0.0f && white_at(boil + 18.0 + 71.0) < 0.02f);
    float past = 0.0f;
    for (const render::WaterVertex& c : v)
        if (c.fall_time < 0.0f && c.position.x > boil + 90.0 + 1e-3) past = std::max(past, c.rapids);
    GIANT_CHECK(past == 0.0f);

    // Gentle rapids (0.08 a metre, no fall): no plunge past their own white's fade (a width).
    world::Water g;
    g.name = "rapids";
    g.kind = world::WaterKind::river;
    g.path = {{0.0, 0.0, 8.0f, 30.0f}, {200.0, 0.0, 8.0f, 14.0f}, {400.0, 0.0, 8.0f, 14.0f}};
    WaterMeshes n;
    n.update(std::vector<world::Water>{g});
    float far_white = 0.0f;
    for (const render::WaterVertex& c : n.vertices())
        if (c.position.x > 208.5) far_white = std::max(far_white, c.rapids);
    GIANT_CHECK(far_white == 0.0f);
}

GIANT_TEST("water meshes: a fall's water is thrown clear of each lip and runs down the rock where that reaches further") {
    GIANT_CHECK(WaterMeshes::fall_lip_speed(2.0) == 2.6 && WaterMeshes::fall_lip_speed(0.0) == 1.0);
    GIANT_CHECK(WaterMeshes::fall_lip_speed(100.0) == 8.0 && WaterMeshes::fall_lip_speed(std::nan("")) == 1.0);
    const double speed = 2.6, g = 9.81;
    // A cascade 1 m down a metre for 10 m, then a sheer 10 m, then level; running at 2 m/s.
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    r.flow = 2.0f;
    r.path = {{0.0, 0.0, 6.0f, 20.0f}, {50.0, 0.0, 6.0f, 20.0f}};
    for (int k = 1; k <= 10; ++k) r.path.push_back({50.0 + k, 0.0, 6.0f, 20.0f - static_cast<float>(k)});
    r.path.push_back({60.0, 0.0, 6.0f, 0.0f});
    r.path.push_back({160.0, 0.0, 6.0f, 0.0f});
    const std::vector<WaterMeshes::FallSheet> sheets = WaterMeshes::fall_sheets(r, false);
    GIANT_CHECK(sheets.size() == 1);
    if (sheets.size() != 1) return;
    const WaterMeshes::FallSheet& s = sheets[0];
    GIANT_CHECK(s.top == 1 && s.foot == 12 && s.rows.size() >= 12);
    GIANT_CHECK(s.rows.front().along == 0.0 && s.rows.front().y == 20.0 && s.rows.front().time == 0.0);
    usize at_points = 0;
    for (usize k = 0; k < s.rows.size(); ++k) {
        const WaterMeshes::FallRow& row = s.rows[k];
        GIANT_CHECK(std::fabs(row.x - (50.0 + row.along)) < 1e-9 && row.z == 0.0 && row.half == 3.0 && row.tx == 1.0);
        if (k > 0) {
            // On down the river and down, later, never back.
            const WaterMeshes::FallRow& last = s.rows[k - 1];
            GIANT_CHECK(row.along >= last.along && row.y <= last.y + 1e-9 && row.time > last.time);
            // Rows through the air come close together; down the rock they sit at the path's points.
            GIANT_CHECK(row.along - last.along <= ((last.air && row.air) ? speed * 0.05 * 1.5 : 1.0) + 1e-9);
        }
        // Never under the rock; down the cascade clear of it by the arc off the step above, at most
        // speed^2 / 2g out; a row at each of its points.
        const double rock = row.along <= 10.0 ? 20.0 - row.along : 0.0;
        GIANT_CHECK(row.y >= rock - 1e-9);
        if (row.along < 10.0) GIANT_CHECK(row.y - rock <= speed * speed / (2.0 * g) + 1e-6);
        if (row.along <= 10.0 && std::fabs(row.along - std::round(row.along)) < 1e-12) ++at_points;
        // Off the sheer lip (10 m along, at 10 m): a free fall from there.
        if (row.along > 10.5 && row.air) {
            GIANT_CHECK(std::fabs(row.y - (10.0 - 0.5 * g * (row.along - 10.0) * (row.along - 10.0) / (speed * speed))) < 1e-9);
        }
    }
    GIANT_CHECK(at_points == 11);
    // It lands on the level water below where that arc comes down to it.
    const WaterMeshes::FallRow& end = s.rows.back();
    GIANT_CHECK(!end.air && std::fabs(end.y) < 1e-3 && std::fabs(end.along - (10.0 + speed * std::sqrt(2.0 * 10.0 / g))) < 1e-3);

    // The river below falling away 0.3 a metre: the arc carries on down to it (no end hanging over it).
    world::Water sloping = r;
    sloping.path = {{0.0, 0.0, 6.0f, 20.0f}, {50.0, 0.0, 6.0f, 20.0f}, {50.0, 0.0, 6.0f, 10.0f}, {150.0, 0.0, 6.0f, -20.0f}};
    const auto on_slope = WaterMeshes::fall_sheets(sloping, false);
    GIANT_CHECK(on_slope.size() == 1);
    if (on_slope.size() == 1) {
        const WaterMeshes::FallRow& e = on_slope[0].rows.back();
        GIANT_CHECK(e.along > speed * std::sqrt(2.0 * 10.0 / g) && std::fabs(e.y - (10.0 - 0.3 * e.along)) < 1e-3);
        GIANT_CHECK(std::fabs(e.y - (20.0 - 0.5 * g * e.along * e.along / (speed * speed))) < 1e-2);
    }
    // A river that ends at its fall, heading -x: the sheet goes straight down from its end (nothing
    // past it, nothing turned to +x); ending in a lake or the sea, thrown out on to that, the way it came.
    world::Water ends = r;
    ends.path = {{100.0, 0.0, 6.0f, 20.0f}, {50.0, 0.0, 6.0f, 20.0f}, {50.0, 0.0, 6.0f, 10.0f}};
    const auto in_air = WaterMeshes::fall_sheets(ends, false);
    GIANT_CHECK(in_air.size() == 1);
    if (in_air.size() == 1) {
        for (const WaterMeshes::FallRow& row : in_air[0].rows) GIANT_CHECK(row.x == 50.0 && row.z == 0.0 && row.tx == -1.0 && row.past == 0.0);
        GIANT_CHECK(in_air[0].rows.size() == 2 && in_air[0].rows.back().y == 10.0);
    }
    const auto in_lake = WaterMeshes::fall_sheets(ends, true);
    GIANT_CHECK(in_lake.size() == 1);
    if (in_lake.size() == 1) {
        const WaterMeshes::FallRow& e = in_lake[0].rows.back();
        GIANT_CHECK(std::fabs(e.x - (50.0 - speed * std::sqrt(2.0 * 10.0 / g))) < 1e-3 && std::fabs(e.y - 10.0) < 1e-3 && e.tx == -1.0);
        for (const WaterMeshes::FallRow& row : in_lake[0].rows) GIANT_CHECK(row.half == 3.0 && row.z == 0.0);
    }
    // A bend at the lip (the river turns from +x to +z under a sheer fall): the sheet stays in the
    // river's channel (down the river below, as far as it is thrown), landing on its water.
    world::Water bent = r;
    bent.path = {{0.0, 0.0, 6.0f, 20.0f}, {50.0, 0.0, 6.0f, 20.0f}, {50.0, 0.0, 6.0f, 10.0f}, {50.0, 80.0, 6.0f, 10.0f}};
    const auto round_bend = WaterMeshes::fall_sheets(bent, false);
    GIANT_CHECK(round_bend.size() == 1);
    if (round_bend.size() == 1) {
        for (const WaterMeshes::FallRow& row : round_bend[0].rows) {
            GIANT_CHECK(row.x == 50.0 && std::fabs(row.z - row.along) < 1e-9 && row.half == 3.0 && row.tz == 1.0);
        }
        GIANT_CHECK(std::fabs(round_bend[0].rows.back().z - speed * std::sqrt(2.0 * 10.0 / g)) < 1e-3);
    }
    WaterMeshes m;
    const std::vector<world::Water> bends{bent};
    m.update(bends);
    usize sheet = 0;
    for (const render::WaterVertex& c : m.vertices()) {
        if (c.fall_time < 0.0f) continue;
        ++sheet;
        // (Its top the river's own corner banks there; below, the river's banks: 3 m either side.)
        GIANT_CHECK(c.fall_width >= 6.0f - 1e-4f && c.fall_width <= 6.0f * 1.5f);
        GIANT_CHECK(c.position.x >= 44.0 && c.position.x <= 56.0 && c.position.z >= -3.0 - 1e-9 && c.position.y <= 20.0 && c.position.y >= 10.0);
    }
    GIANT_CHECK(sheet >= 12);
    // Stairs (five sheer 2 m steps, treads a metre long): the water thrown off one flies over the
    // lips below it; each sheet starts where the last came down, none over another, and the falls'
    // drops add up to the stairs' own.
    world::Water stairs = r;
    stairs.path = {{0.0, 0.0, 6.0f, 20.0f}, {50.0, 0.0, 6.0f, 20.0f}};
    for (int k = 1; k <= 5; ++k) {
        stairs.path.push_back({50.0 + (k - 1), 0.0, 6.0f, 20.0f - 2.0f * static_cast<float>(k)});
        stairs.path.push_back({50.0 + k, 0.0, 6.0f, 20.0f - 2.0f * static_cast<float>(k)});
    }
    stairs.path.push_back({150.0, 0.0, 6.0f, 10.0f});
    const auto steps = WaterMeshes::fall_sheets(stairs, false);
    GIANT_CHECK(!steps.empty() && steps.size() < 5);
    double came_down = 0.0, dropped = 0.0;
    for (const WaterMeshes::FallSheet& f : steps) {
        GIANT_CHECK(f.rows.front().x >= came_down - 1e-9);
        came_down = f.rows.back().x;
        dropped += f.rows.front().y - f.rows.back().y;
    }
    GIANT_CHECK(dropped <= 10.0 + 1e-6 && dropped >= 6.0);
    // A chute 60 m long (0.4 a metre) at 1.5 m/s: rows only at its points (straight between them),
    // its time counting on past half a minute; a fall 400 m high over a kilometre: whole, to its foot.
    world::Water chute = r;
    chute.flow = 1.5f;
    chute.path = {{0.0, 0.0, 6.0f, 30.0f}, {10.0, 0.0, 6.0f, 30.0f}, {40.0, 0.0, 6.0f, 18.0f}, {70.0, 0.0, 6.0f, 6.0f}, {170.0, 0.0, 6.0f, 6.0f}};
    const auto long_chute = WaterMeshes::fall_sheets(chute, false);
    GIANT_CHECK(long_chute.size() == 1);
    if (long_chute.size() == 1) {
        GIANT_CHECK(long_chute[0].rows.size() < 40 && long_chute[0].rows.back().time > 25.0);
        GIANT_CHECK(long_chute[0].rows.back().x == 70.0 && long_chute[0].rows.back().y == 6.0);
    }
    world::Water high = r;
    high.flow = 0.5f;
    high.path = {{0.0, 0.0, 6.0f, 400.0f}, {1000.0, 0.0, 6.0f, 0.0f}};
    const auto km = WaterMeshes::fall_sheets(high, false);
    GIANT_CHECK(km.size() == 1 && km[0].rows.back().x == 1000.0 && km[0].rows.back().y == 0.0 && km[0].rows.size() < 5000);
    // Water stepping up again just past a fall (a level never above the row before it).
    world::Water up = r;
    up.path = {{0.0, 0.0, 6.0f, 10.0f}, {10.0, 0.0, 6.0f, 10.0f}, {10.0, 0.0, 6.0f, 8.4f}, {10.3, 0.0, 6.0f, 8.4f},
               {10.3, 0.0, 6.0f, 10.5f}, {20.0, 0.0, 6.0f, 10.5f}};
    for (const WaterMeshes::FallSheet& f : WaterMeshes::fall_sheets(up, false)) {
        for (usize k = 1; k < f.rows.size(); ++k) GIANT_CHECK(f.rows[k].y <= f.rows[k - 1].y && f.rows[k].y <= 10.0);
    }

    // As the river's water: the fall's stretches are drawn as its sheet alone (no flat stretch under it).
    const std::vector<world::Water> water{r};
    m.update(water);
    usize flat_on_fall = 0;
    sheet = 0;
    for (const render::WaterVertex& c : m.vertices()) {
        if (c.fall_time >= 0.0f) {
            ++sheet;
        } else if (c.position.x > 50.0 + 1e-6 && c.position.x < 60.0 - 1e-6) {
            ++flat_on_fall;
        }
    }
    GIANT_CHECK(sheet == 2 * s.rows.size() && flat_on_fall == 0);
    // A drop under 1.5 m is no fall; a river that does not flow, or hidden, has no sheet (drawn flat).
    world::Water small = r;
    small.path = {{0.0, 0.0, 6.0f, 5.0f}, {50.0, 0.0, 6.0f, 5.0f}, {50.0, 0.0, 6.0f, 4.0f}, {90.0, 0.0, 6.0f, 4.0f}};
    GIANT_CHECK(WaterMeshes::fall_sheets(small, false).empty());
    world::Water dry = r;
    dry.flow = 0.0f;
    GIANT_CHECK(WaterMeshes::fall_sheets(dry, false).empty());
    dry.flow = std::nanf("");
    GIANT_CHECK(WaterMeshes::fall_sheets(dry, false).empty());
    world::Water hidden = r;
    hidden.visible = false;
    GIANT_CHECK(WaterMeshes::fall_sheets(hidden, false).empty());
    // A cascade 500 m high of 5000 steps: a row a step, no more than a few a step.
    world::Water tall = r;
    tall.path = {{0.0, 0.0, 6.0f, 500.0f}};
    for (int k = 1; k <= 5000; ++k) tall.path.push_back({0.2 * k, 0.0, 6.0f, 500.0f - 0.1f * static_cast<float>(k)});
    const auto cascade = WaterMeshes::fall_sheets(tall, false);
    GIANT_CHECK(cascade.size() == 1 && cascade[0].rows.size() >= 5001 && cascade[0].rows.size() < 5200);
}

GIANT_TEST("water meshes: rivers of every odd shape (points on top of each other, no width, cliffs a kilometre high, turning back, no flow) cut to finite sheets") {
    u32 state = 0x9e3779b9u;
    const auto next = [&] {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    };
    const auto unit = [&] { return static_cast<double>(next() >> 8) / 16777216.0; };
    WaterMeshes m;
    usize sheets = 0;
    for (int round = 0; round < 3000; ++round) {
        world::Water r;
        r.name = "river";
        r.kind = world::WaterKind::river;
        const u32 kind = next() % 6;
        r.flow = kind == 0 ? 0.0f : (kind == 1 ? 100.0f : static_cast<float>(unit() * 6.0));
        const usize points = 2 + next() % 14;
        double x = unit() * 1.0e5 - 5.0e4, z = unit() * 1.0e5 - 5.0e4, level = unit() * 2000.0;
        double heading = unit() * 6.28;
        for (usize p = 0; p < points; ++p) {
            const u32 step = next() % 8;
            // A hair on, on top of the last, a metre, a long reach; turning a little or right back.
            const double run = step == 0 ? 0.0 : (step == 1 ? 1e-7 : (step < 5 ? unit() * 2.0 : unit() * 200.0));
            heading += (next() % 5 == 0) ? 3.14159 : (unit() - 0.5);
            x += std::cos(heading) * run;
            z += std::sin(heading) * run;
            const u32 fall = next() % 6;
            level -= fall == 0 ? unit() * 1000.0 : (fall < 3 ? unit() * 3.0 : (fall == 3 ? 0.0 : unit() * 0.05));
            const float width = next() % 9 == 0 ? 0.0f : static_cast<float>(unit() * 60.0);
            r.path.push_back({x, z, width, static_cast<float>(level)});
        }
        const std::vector<world::Water> water{r};
        m.update(water);
        const auto v = m.vertices();
        const auto idx = m.indices();
        GIANT_CHECK(idx.size() % 3 == 0);
        for (const u32 i : idx) GIANT_CHECK(i < v.size());
        usize sheet = 0;
        for (const render::WaterVertex& c : v) {
            const bool finite = std::isfinite(c.position.x) && std::isfinite(c.position.y) && std::isfinite(c.position.z) &&
                                std::isfinite(c.flow_x) && std::isfinite(c.flow_z) && std::isfinite(c.slope_x) &&
                                std::isfinite(c.slope_z) && std::isfinite(c.rapids) && std::isfinite(c.fall_time) &&
                                std::isfinite(c.fall_across) && std::isfinite(c.fall_width);
            GIANT_CHECK(finite);
            if (!finite) return;
            GIANT_CHECK(std::fabs(c.slope_x) <= 10.0f + 1e-4f && std::fabs(c.slope_z) <= 10.0f + 1e-4f);
            if (c.fall_time >= 0.0f) {
                ++sheet;
                GIANT_CHECK(c.fall_across >= 0.0f && c.fall_across <= c.fall_width + 1e-3f && c.rapids == 1.0f);
                // (Within the river's own heights.)
                GIANT_CHECK(c.position.y <= r.path.front().level + 1e-3 && c.position.y >= r.path.back().level - 1e-3);
            }
        }
        sheets += sheet;
        // Each sheet's rows: on down the river and down, later, in the river's channel, its width
        // the river's there, never above its top, and never past the end of a river that ends in
        // the air; one sheet never starts above where the last came down.
        for (const bool still : {false, true}) {
            usize landed_at = 0;
            for (const WaterMeshes::FallSheet& f : WaterMeshes::fall_sheets(r, still, r.path.back().level)) {
                GIANT_CHECK(f.top < f.foot && f.foot < r.path.size() && f.rows.size() >= 2 && f.top >= landed_at);
                landed_at = f.rows.back().stretch;
                for (usize k = 0; k < f.rows.size(); ++k) {
                    const WaterMeshes::FallRow& row = f.rows[k];
                    GIANT_CHECK(std::isfinite(row.x) && std::isfinite(row.z) && std::isfinite(row.y) && std::isfinite(row.time));
                    GIANT_CHECK(std::fabs(std::hypot(row.tx, row.tz) - 1.0) < 1e-9 && row.half >= 0.0 && row.half <= 30.0);
                    GIANT_CHECK(row.stretch + 1 < r.path.size() && row.part >= 0.0 && row.part <= 1.0);
                    // (In the river's channel: on its path there, or straight on past its end.)
                    const world::RiverPoint& p0 = r.path[row.stretch];
                    const world::RiverPoint& p1 = r.path[row.stretch + 1];
                    GIANT_CHECK(std::fabs(row.x - (p0.x + (p1.x - p0.x) * row.part + row.tx * row.past)) < 1e-6);
                    GIANT_CHECK(std::fabs(row.z - (p0.z + (p1.z - p0.z) * row.part + row.tz * row.past)) < 1e-6);
                    GIANT_CHECK(row.past >= 0.0 && (still || row.past == 0.0) && row.y <= r.path[f.top].level + 1e-9);
                    if (k == 0) continue;
                    const WaterMeshes::FallRow& last = f.rows[k - 1];
                    GIANT_CHECK(row.along >= last.along && row.y <= last.y + 1e-6 && row.time >= last.time);
                    GIANT_CHECK(row.along > last.along || row.y < last.y);
                }
                if (!still) {
                    // (Not past the river's end.)
                    double length = 0.0;
                    for (usize q = f.top; q + 1 < r.path.size(); ++q) {
                        length += std::hypot(r.path[q + 1].x - r.path[q].x, r.path[q + 1].z - r.path[q].z);
                    }
                    GIANT_CHECK(f.rows.back().along <= length + 1e-9);
                }
                GIANT_CHECK(f.rows.back().y >= r.path.back().level - 1e-6);
            }
        }
    }
    GIANT_CHECK(sheets > 10000);
}

GIANT_TEST("water meshes: a low step a few metres long is less white across a broad river, whole across a brook, or as long as half the river's width") {
    // Falls 0.09 a metre over `run` metres from 100 on (a point each `apart` of it), level before and after.
    const auto most_white = [](float width, double run, double apart, double fall) {
        world::Water r;
        r.name = "river";
        r.kind = world::WaterKind::river;
        for (const double x : {0.0, 40.0, 80.0}) r.path.push_back({x, 0.0, width, 10.0f});
        for (double x = 0.0; x < run - 1e-6; x += apart) r.path.push_back({100.0 + x, 0.0, width, static_cast<float>(10.0 - fall * x)});
        for (const double x : {0.0, 40.0, 80.0}) r.path.push_back({100.0 + run + x, 0.0, width, static_cast<float>(10.0 - fall * run)});
        const std::vector<world::Water> waters{r};
        WaterMeshes m;
        m.update(waters);
        float most = 0.0f;
        for (const render::WaterVertex& v : m.vertices()) most = std::max(most, v.rapids);
        return static_cast<double>(most);
    };
    const double whole = (0.09 - 0.02) / (0.1 - 0.02);
    GIANT_CHECK(std::fabs(most_white(4.0f, 4.0, 4.0, 0.09) - whole) < 0.01);           // a brook's
    GIANT_CHECK(std::fabs(most_white(24.0f, 4.0, 4.0, 0.09) - whole * 4.0 / 12.0) < 0.01); // 4 m of the 12 half its width is
    GIANT_CHECK(std::fabs(most_white(24.0f, 4.0, 1.0, 0.09) - whole * 4.0 / 12.0) < 0.01); // however many points it has
    GIANT_CHECK(std::fabs(most_white(24.0f, 20.0, 4.0, 0.09) - whole) < 0.01);          // a long one
    GIANT_CHECK(most_white(24.0f, 4.0, 4.0, 0.3) > 0.99);                                // a metre down in 4 m is no low step
    // The most white in each stretch of a river 24 m wide, 10 m high until 100 m on, then down by `steps` (run, drop).
    const auto whites = [](const std::vector<std::pair<double, double>>& steps, std::vector<double> at) {
        world::Water r;
        r.name = "river";
        r.kind = world::WaterKind::river;
        double x = 100.0, level = 10.0;
        r.path = {{0.0, 0.0, 24.0f, 10.0f}, {50.0, 0.0, 24.0f, 10.0f}, {x, 0.0, 24.0f, 10.0f}};
        for (const auto& [run, drop] : steps) r.path.push_back({x += run, 0.0, 24.0f, static_cast<float>(level -= drop)});
        r.path.push_back({x + 60.0, 0.0, 24.0f, static_cast<float>(level)});
        const std::vector<world::Water> waters{r};
        WaterMeshes m;
        m.update(waters);
        for (double& v : at) {
            const double here = v;
            v = 0.0;
            for (const render::WaterVertex& w : m.vertices()) if (std::fabs(w.position.x - here) < 1e-3) v = std::max(v, static_cast<double>(w.rapids));
        }
        return at;
    };
    // A sheer one is steep still, if less white; a point given twice changes nothing.
    const double sheer = whites({{0.0, 0.4}}, {100.0})[0];
    GIANT_CHECK(sheer > 0.2 && sheer < 0.3);
    GIANT_CHECK(std::fabs(whites({{8.0, 0.4}, {8.0, 0.4}}, {108.0})[0] - whites({{8.0, 0.4}, {0.0, 0.0}, {8.0, 0.4}}, {108.0})[0]) < 1e-3);
    // A steep crest is no less white than the milder water it runs into, and that water a little steeper no jump.
    double crest = -1.0;
    for (double mild = 0.03; mild < 0.1; mild += 0.002) {
        const std::vector<double> got = whites({{3.0, 0.3}, {8.0, 8.0 * mild}}, {100.0, 111.0});
        GIANT_CHECK(got[0] >= got[1] - 0.02);
        if (crest >= 0.0) GIANT_CHECK(std::fabs(got[0] - crest) < 0.15);
        crest = got[0];
    }
    // Wider bit by bit: less white bit by bit, never at a jump.
    double before = most_white(4.0f, 4.0, 4.0, 0.09);
    for (float width = 4.5f; width <= 40.0f; width += 0.5f) {
        const double now = most_white(width, 4.0, 4.0, 0.09);
        GIANT_CHECK(now <= before + 1e-3 && before - now < 0.06);
        before = now;
    }
}

GIANT_TEST("water meshes: across a broad river a rapid's white thins out over a length to match, over stretches however short; a small step's does not") {
    // Level, 2 m down in 20 m, level again, a point each 4 m; 26 m wide: k_white_broad of the 20 m over
    // k_white_broad_from, 16 m, below it, and half that above.
    const auto river = [](float width, double drop) {
        world::Water r;
        r.name = "river";
        r.kind = world::WaterKind::river;
        for (int k = 0; k <= 60; ++k) r.path.push_back({4.0 * k, 0.0, width, static_cast<float>(10.0 - drop * std::clamp((4.0 * k - 100.0) / 20.0, 0.0, 1.0))});
        return std::vector<world::Water>{r};
    };
    const auto rapids = [](const WaterMeshes& m, double x) {
        float most = -1.0f;
        for (const render::WaterVertex& v : m.vertices()) if (std::fabs(v.position.x - x) < 1e-3) most = std::max(most, v.rapids);
        return most;
    };
    WaterMeshes broad;
    broad.update(river(26.0f, 2.0));
    const float whole = rapids(broad, 112.0);
    GIANT_CHECK(whole > 0.9f);
    for (int k = 0; k <= 60; ++k) {
        const double x = 4.0 * k;
        const double want = x < 100.0 ? 1.0 - (100.0 - x) / 8.0 : x > 120.0 ? 1.0 - (x - 120.0) / 16.0 : 1.0;
        GIANT_CHECK(std::fabs(static_cast<double>(rapids(broad, x)) - static_cast<double>(whole) * std::clamp(want, 0.0, 1.0)) < 0.01);
    }
    // No line where one stretch meets the next: corners at one place agree.
    for (const render::WaterVertex& a : broad.vertices())
        for (const render::WaterVertex& b : broad.vertices())
            if (std::fabs(a.position.x - b.position.x) < 1e-4 && std::fabs(a.position.z - b.position.z) < 1e-4) GIANT_CHECK(a.rapids == b.rapids);
    // A great one's reaches at least as far as its drop says: 24 m wide, 6 m down, 18 m below it (k_white_carried).
    {
        const std::vector<world::Water> great = river(24.0f, 6.0);
        WaterMeshes m;
        m.update(great);
        GIANT_CHECK(rapids(m, 120.0) == 1.0f && std::fabs(rapids(m, 136.0) - 2.0f / 18.0f) < 0.01f && rapids(m, 140.0) == 0.0f);
    }
    // Two of them with 24 m of level water between: whitest at either, clearest where the two thinnings cross, the
    // same however many points it has there.
    for (const bool few : {false, true}) {
        world::Water r = river(26.0f, 0.0)[0];
        r.path.clear();
        for (const double x : {0.0, 100.0, 120.0, 144.0, 164.0, 260.0}) r.path.push_back({x, 0.0, 26.0f, x <= 100.0 ? 10.0f : x <= 144.0 && x >= 120.0 ? 8.0f : x >= 164.0 ? 6.0f : 8.0f});
        if (!few) for (int k = 1; k < 12; ++k) r.path.insert(r.path.begin() + 2 + k, {120.0 + 2.0 * k, 0.0, 26.0f, 8.0f});
        const std::vector<world::Water> two{r};
        WaterMeshes m;
        m.update(two);
        float least = 2.0f;
        for (const render::WaterVertex& v : m.vertices()) if (v.position.x > 121.0 && v.position.x < 143.0) least = std::min(least, v.rapids);
        GIANT_CHECK(least < 0.05f);
    }
    // Small steps joined by water a little steep are no great rapid: clear 4 m below the last.
    {
        world::Water r = river(26.0f, 0.0)[0];
        r.path.clear();
        double x = 0.0, level = 10.0;
        const auto add = [&](double run, double drop) {
            x += run;
            level -= drop;
            r.path.push_back({x, 0.0, 26.0f, static_cast<float>(level)});
        };
        for (int k = 0; k < 6; ++k) add(3.0, 0.4), add(20.0, 0.5);
        const double last = x - 20.0;
        const std::vector<world::Water> steps{r};
        WaterMeshes m;
        m.update(steps);
        for (const render::WaterVertex& v : m.vertices()) if (v.position.x > last + 4.0 && v.position.x < x - 1.0) GIANT_CHECK(v.rapids < 0.1f);
    }
    // One that ends 6 m short of a lake: as white where its plume begins as where the river ends, no line across the mouth.
    {
        world::Water r = river(26.0f, 2.0)[0];
        std::erase_if(r.path, [](const world::RiverPoint& p) { return p.x > 150.0; });
        world::Water lake;
        lake.name = "lake";
        lake.kind = world::WaterKind::lake;
        lake.level = 8.0f;
        lake.outline = {{128.0, -80.0}, {300.0, -80.0}, {300.0, 80.0}, {128.0, 80.0}};
        const std::vector<world::Water> both{r, lake};
        WaterMeshes m;
        m.update(both);
        usize met = 0;
        for (const render::WaterVertex& a : m.vertices())
            for (const render::WaterVertex& b : m.vertices())
                if (&a < &b && a.position.x > 118.0 && a.position.x < 150.0 && a.course_along >= 0.0f && b.course_along >= 0.0f &&
                    std::fabs(a.position.x - b.position.x) < 1e-4 && std::fabs(a.position.z - b.position.z) < 1e-4) {
                    GIANT_CHECK(std::fabs(a.rapids - b.rapids) < 0.02f);
                    ++met;
                }
        GIANT_CHECK(met > 0);
    }
    // A long low rapid, 0.48 m down in 20 m: its white is gone half its length below it, and gathers over
    // k_white_broad's half above it, no line across.
    {
        WaterMeshes low;
        low.update(river(26.0f, 0.48));
        const float its = rapids(low, 112.0);
        GIANT_CHECK(its > 0.0f);
        for (int k = 0; k <= 60; ++k) {
            const double x = 4.0 * k;
            const double want = x < 100.0 ? 1.0 - (100.0 - x) / 8.0 : x > 120.0 ? 1.0 - (x - 120.0) / 10.0 : 1.0;
            GIANT_CHECK(std::fabs(static_cast<double>(rapids(low, x)) - static_cast<double>(its) * std::clamp(want, 0.0, 1.0)) < 0.01 * static_cast<double>(its));
        }
    }
    // A gentle rapid that runs into a whiter one: as that one's slope is changed bit by bit, the white 3 m below it
    // never jumps (whether the two count as one rapid goes by degrees).
    {
        double before = -1.0;
        for (double fall = 0.06; fall < 0.1; fall += 0.001) {
            world::Water r = river(26.0f, 0.0)[0];
            r.path.clear();
            r.path = {{0.0, 0.0, 26.0f, 10.0f}, {50.0, 0.0, 26.0f, 10.0f}, {66.0, 0.0, 26.0f, 9.52f}, {70.0, 0.0, 26.0f, static_cast<float>(9.52 - 4.0 * fall)}};
            for (const double x : {71.0, 73.0, 80.0, 160.0}) r.path.push_back({x, 0.0, 26.0f, static_cast<float>(9.52 - 4.0 * fall)});
            const std::vector<world::Water> row{r};
            WaterMeshes m;
            m.update(row);
            const double now = static_cast<double>(rapids(m, 73.0));
            if (before >= 0.0) GIANT_CHECK(std::fabs(now - before) < 0.03);
            before = now;
        }
        GIANT_CHECK(before > 0.0);
    }
    // A short step of 0.4 m (no tail: a broad river's small steps are no white stairs), and a brook, as they were.
    WaterMeshes step, brook;
    {
        world::Water r = river(26.0f, 0.0)[0];
        for (world::RiverPoint& p : r.path) if (p.x > 110.0) p.level -= 0.4f; // (within one stretch of 4 m)
        const std::vector<world::Water> one{r};
        step.update(one);
    }
    brook.update(river(5.0f, 2.0));
    GIANT_CHECK(rapids(step, 112.0) > 0.0f && rapids(step, 112.0) < 0.5f && rapids(step, 108.0) > 0.0f && rapids(step, 115.0) <= 0.0f && rapids(step, 116.0) == 0.0f && rapids(step, 104.0) == 0.0f);
    GIANT_CHECK(rapids(brook, 128.0) == 0.0f && rapids(brook, 96.0) == 0.0f);
}

GIANT_TEST("water meshes: a river foams in rapids where it falls steeply, calm where level, the white fading") {
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    // Level for 100 m, then 3 m down in 20 m (0.15 a metre), then level again; 8 m wide.
    r.path = {{0.0, 0.0, 8.0f, 10.0f}, {100.0, 0.0, 8.0f, 10.0f}, {120.0, 0.0, 8.0f, 7.0f}, {220.0, 0.0, 8.0f, 7.0f}};
    WaterMeshes m;
    const std::vector<world::Water> water{r};
    m.update(water);
    const auto v = m.vertices();
    // The level stretches cut where their white fades (a metre above the chute, a width, 8 m, below it), the chute whole:
    // and each half a metre in from where they meet, where its slope has turned to its own: 3 + 3 + 3 quads, their
    // corners shared across each cut (4 + 4 + 4 cuts of two).
    GIANT_CHECK(v.size() == 24 && m.indices().size() == 54);
    if (v.size() != 24) return;
    const auto rapids_at = [&](double x) {
        float most = -1.0f;
        for (const render::WaterVertex& c : v) {
            if (std::fabs(c.position.x - x) < 1e-3) most = std::max(most, c.rapids);
        }
        return most;
    };
    const auto least_at = [&](double x) {
        float least = 2.0f;
        for (const render::WaterVertex& c : v) {
            if (std::fabs(c.position.x - x) < 1e-3) least = std::min(least, c.rapids);
        }
        return least;
    };
    // Glassy until a metre above the chute (k_white_gathers), all white on it, fading over 8 m below it, and no line where one
    // quad meets the next: corners at one place agree.
    GIANT_CHECK(rapids_at(0.0) == 0.0f && rapids_at(99.0) == 0.0f && least_at(99.0) == 0.0f);
    GIANT_CHECK(rapids_at(100.0) == 1.0f && least_at(100.0) == 1.0f && least_at(120.0) == 1.0f);
    GIANT_CHECK(rapids_at(128.0) == 0.0f && rapids_at(220.0) == 0.0f);
    for (const render::WaterVertex& a : v) {
        for (const render::WaterVertex& b : v) {
            if (std::fabs(a.position.x - b.position.x) < 1e-4 && std::fabs(a.position.z - b.position.z) < 1e-4) GIANT_CHECK(a.rapids == b.rapids);
        }
    }
    // Each point's slope its stretches' averaged: the chute's ends half of its 0.15.
    GIANT_CHECK(least_at(100.0) == 1.0f);
    for (const render::WaterVertex& c : v) {
        if (std::fabs(c.position.x - 100.0) < 1e-3 || std::fabs(c.position.x - 120.0) < 1e-3) GIANT_CHECK(std::fabs(c.slope_x - -0.075f) < 1e-6f);
        if (std::fabs(c.position.x) < 1e-3) GIANT_CHECK(c.slope_x == 0.0f);
    }
    // (Turning from one slope to the other within k_slope_turns of where they meet: the chute's middle its own.)
    usize turned = 0;
    for (const render::WaterVertex& c : v) {
        if (std::fabs(c.position.x - 100.5) < 1e-3 || std::fabs(c.position.x - 119.5) < 1e-3) {
            GIANT_CHECK(std::fabs(c.slope_x - -0.15f) < 1e-6f);
            ++turned;
        }
        if (std::fabs(c.position.x - 99.5) < 1e-3 || std::fabs(c.position.x - 120.5) < 1e-3) {
            GIANT_CHECK(std::fabs(c.slope_x) < 1e-6f);
            ++turned;
        }
    }
    GIANT_CHECK(turned == 8);
    // A brook's steps, 0.7 m down in a metre and a pool of 3 m: each pool lit level and clear in its middle.
    {
        world::Water brook = r;
        brook.path.clear();
        for (int k = 0; k < 12; ++k) {
            const double x = 4.0 * k;
            const float level = 20.0f - 0.7f * static_cast<float>(k);
            brook.path.push_back({x, 0.0, 4.0f, level});
            brook.path.push_back({x + 3.0, 0.0, 4.0f, level - 0.01f});
        }
        const std::vector<world::Water> brooks{brook};
        WaterMeshes steps;
        steps.update(brooks);
        const auto s = steps.vertices();
        const auto idx = steps.indices();
        const auto drawn = [&](double x, auto of) { // (along the river by its bank, where its steps' lips do not bow, as its triangles draw it)
            for (usize k = 0; k + 2 < idx.size(); k += 3) {
                const render::WaterVertex &a = s[idx[k]], &b = s[idx[k + 1]], &c = s[idx[k + 2]];
                const double d = (b.position.z - c.position.z) * (a.position.x - c.position.x) + (c.position.x - b.position.x) * (a.position.z - c.position.z);
                if (std::fabs(d) < 1e-9) continue;
                const double u = ((b.position.z - c.position.z) * (x - c.position.x) + (c.position.x - b.position.x) * (-1.9 - c.position.z)) / d;
                const double w = ((c.position.z - a.position.z) * (x - c.position.x) + (a.position.x - c.position.x) * (-1.9 - c.position.z)) / d;
                if (u < -1e-9 || w < -1e-9 || u + w > 1.0 + 1e-9) continue;
                return u * static_cast<double>(of(a)) + w * static_cast<double>(of(b)) + (1.0 - u - w) * static_cast<double>(of(c));
            }
            return 99.0;
        };
        for (int k = 1; k < 11; ++k) {
            const double x = 4.0 * k;
            for (const double in : {0.6, 1.5, 2.4}) GIANT_CHECK(std::fabs(drawn(x + in, [](const render::WaterVertex& c) { return c.slope_x; })) < 0.02);
            GIANT_CHECK(drawn(x + 3.5, [](const render::WaterVertex& c) { return c.slope_x; }) < -0.6);
            GIANT_CHECK(drawn(x + 2.0, [](const render::WaterVertex& c) { return c.rapids; }) < 0.1);
            GIANT_CHECK(drawn(x + 3.5, [](const render::WaterVertex& c) { return c.rapids; }) > 0.99);
        }
    }
    // A waterfall (two points at one place, 3 m apart in level): a sheet thrown off its lip in an arc
    // (its rows evenly apart in the time fallen, from the lip to where it lands on the water below,
    // further out the further down, steepening), all white; the level water either side white where
    // it meets it, fading over 8 m.
    r.path = {{0.0, 0.0, 8.0f, 10.0f}, {100.0, 0.0, 8.0f, 10.0f}, {100.0, 0.0, 8.0f, 7.0f}, {200.0, 0.0, 8.0f, 7.0f}};
    const std::vector<world::Water> fall{r};
    m.update(fall);
    const auto f = m.vertices();
    usize sheer = 0;
    const double thrown = WaterMeshes::fall_lip_speed(r.flow) * std::sqrt(2.0 * 3.0 / 9.81);
    const double whole = std::sqrt(2.0 * 3.0 / 9.81);
    double last_x = 100.0 - 1e-9, last_y = 10.0 + 1e-9;
    float last_slope = 1.0f;
    for (const render::WaterVertex& c : f) {
        if (c.fall_time >= 0.0f) {
            GIANT_CHECK(c.rapids == 1.0f && c.fall_width == 8.0f && (c.fall_across == 0.0f || c.fall_across == 8.0f));
            GIANT_CHECK(std::fabs(c.position.z) == 4.0 && (c.position.z > 0.0) == (c.fall_across == 0.0f));
            // Where the water is after that long falling free, level at the lip's speed.
            const double t = c.fall_time;
            GIANT_CHECK(std::fabs(c.position.x - (100.0 + thrown * t / whole)) < 1e-3);
            GIANT_CHECK(std::fabs(c.position.y - (10.0 - 0.5 * 9.81 * t * t)) < 1e-3);
            if (sheer % 2 == 0) {
                GIANT_CHECK(c.position.x > last_x && c.position.y < last_y && c.slope_x <= last_slope && c.slope_z == 0.0f);
                last_x = c.position.x;
                last_y = c.position.y;
                last_slope = c.slope_x;
            }
            ++sheer;
        }
        // (Calm above the fall; below it the pool's foam is carried a long way down: test of its own.)
        if (std::fabs(c.position.x) < 1e-6 || std::fabs(c.position.x - 92.0) < 1e-6) {
            GIANT_CHECK(c.rapids == 0.0f && c.slope_x == 0.0f);
        }
    }
    // A row every twentieth of a second of falling, from the lip to the water below.
    GIANT_CHECK(sheer >= 2 * 16 && sheer <= 2 * 20 && std::fabs(last_x - (100.0 + thrown)) < 1e-3 && std::fabs(last_y - 7.0) < 1e-3);
    GIANT_CHECK(thrown > 0.5 && thrown < 8.0);
    // A gentler fall (0.06 a metre): half.
    r.path = {{0.0, 0.0, 8.0f, 10.0f}, {100.0, 0.0, 8.0f, 10.0f}, {120.0, 0.0, 8.0f, 8.8f}, {220.0, 0.0, 8.0f, 8.8f}};
    const std::vector<world::Water> gentle{r};
    m.update(gentle);
    float most = 0.0f;
    for (const render::WaterVertex& c : m.vertices()) most = std::max(most, c.rapids);
    GIANT_CHECK(std::fabs(most - 0.5f) < 0.01f);
}

GIANT_TEST("water meshes: down a stepped fall the sheet's slope runs smooth from row to row, not steep and flat by turns") {
    // A recipe's fall cut in steps: 1.6 m down in a metre, then 0.4 m in the next, eight times over; 6 m wide.
    world::Water r;
    r.name = "steps";
    r.kind = world::WaterKind::river;
    r.flow = 1.0f;
    r.path.push_back({0.0, 0.0, 6.0f, 40.0f});
    for (int k = 0; k <= 16; ++k)
        r.path.push_back({50.0 + k, 0.0, 6.0f, 40.0f - 2.0f * static_cast<float>(k / 2) - (k % 2 == 1 ? 1.6f : 0.0f)});
    r.path.push_back({120.0, 0.0, 6.0f, 24.0f});
    WaterMeshes m;
    m.update(std::vector<world::Water>{r});
    std::vector<std::pair<float, float>> rows; // (seconds fallen, slope)
    for (const render::WaterVertex& c : m.vertices())
        if (c.fall_time >= 0.0f && c.fall_across == 0.0f) rows.push_back({c.fall_time, std::hypot(c.slope_x, c.slope_z)});
    std::sort(rows.begin(), rows.end());
    GIANT_CHECK(rows.size() >= 16);
    float jump = 0.0f, least = 1e9f, most = 0.0f;
    for (usize k = 3; k + 3 < rows.size(); ++k) { // (its middle: the lip and the foot turn)
        jump = std::max(jump, std::fabs(rows[k].second - rows[k - 1].second));
        least = std::min(least, rows[k].second);
        most = std::max(most, rows[k].second);
    }
    GIANT_CHECK(jump < 0.5f && least > 0.6f && most < 1.6f);
}

GIANT_TEST("water meshes: a river's corners know their place down its course and across it; the course wraps at a cut, never inside a triangle") {
    // 6 m wide, round a bend, 1,300 m long: its course wraps (every 512 m) twice, once inside a long stretch.
    world::Water r;
    r.name = "long";
    r.kind = world::WaterKind::river;
    r.flow = 1.5f;
    r.path = {{0.0, 0.0, 6.0f, 20.0f},   {100.0, 0.0, 6.0f, 20.0f},  {100.0, 300.0, 6.0f, 20.0f},
              {700.0, 300.0, 6.0f, 20.0f}, {700.0, 412.0, 6.0f, 20.0f}, {1000.0, 412.0, 6.0f, 20.0f}};
    WaterMeshes m;
    m.update(std::vector<world::Water>{r});
    const auto v = m.vertices();
    const auto idx = m.indices();
    const float period = render::k_water_course_period;
    GIANT_CHECK(!v.empty() && idx.size() % 3 == 0);
    usize at_start = 0, at_wrap_end = 0, at_wrap_start = 0;
    for (const render::WaterVertex& c : v) {
        GIANT_CHECK(c.course_along >= 0.0f && c.course_along <= period && c.fall_time < 0.0f);
        if (c.course_along == 0.0f) ++(std::fabs(c.position.x) < 1e-6 ? at_start : at_wrap_start);
        if (c.course_along == period) ++at_wrap_end;
    }
    // (Corners come in pairs across: the left bank's at 0, the right's at the river's width there, 6 m, more
    // across a bend's mitre.)
    GIANT_CHECK(v.size() % 2 == 0);
    for (usize k = 0; k + 1 < v.size(); k += 2) {
        GIANT_CHECK(v[k].course_across == 0.0f && v[k + 1].course_across > 5.9f && v[k + 1].course_across < 9.0f);
        GIANT_CHECK(v[k].course_width == v[k + 1].course_across && v[k + 1].course_width == v[k + 1].course_across);
        GIANT_CHECK(v[k].course_along == v[k + 1].course_along);
    }
    // Its first corners at 0; at each wrap (512 m down: x 212 on the third stretch; 1,024 m: where the fourth
    // stretch ends and the fifth starts, each stretch its own corners) a pair at the period and a pair at 0.
    GIANT_CHECK(at_start == 2 && at_wrap_start == 4 && at_wrap_end == 4);
    // No triangle spans a wrap: its corners' places lie within its own length of each other (and a width); and down the
    // first, straight stretch the place is the distance from the river's start.
    for (usize t = 0; t + 2 < idx.size(); t += 3) {
        const render::WaterVertex& a = v[idx[t]];
        const render::WaterVertex& b = v[idx[t + 1]];
        const render::WaterVertex& c = v[idx[t + 2]];
        const float least = std::min({a.course_along, b.course_along, c.course_along});
        const float most = std::max({a.course_along, b.course_along, c.course_along});
        const double longest = std::max({std::hypot(a.position.x - b.position.x, a.position.z - b.position.z),
                                         std::hypot(a.position.x - c.position.x, a.position.z - c.position.z),
                                         std::hypot(b.position.x - c.position.x, b.position.z - c.position.z)});
        // (At a bend the inner bank is shorter than the course by up to the river's width.)
        GIANT_CHECK(static_cast<double>(most - least) <= longest + 6.0 + 1e-3);
        for (const render::WaterVertex* q : {&a, &b, &c}) {
            if (q->position.x < 90.0 && std::fabs(q->position.z) < 3.5)
                GIANT_CHECK(std::fabs(static_cast<double>(q->course_along) - q->position.x) < 1e-3);
        }
    }

    // Straight rivers down x, whose place down the course is known from x alone: one stretch 1,500 m long (two
    // wraps inside it), and one whose second stretch starts a hair short of the first wrap (too near its start
    // for a cut: it starts past the wrap, or every corner after it lay a period too far, all at the period).
    for (const double second : {1500.0, 511.9999999, 512.0, 512.0000001, 1024.0}) {
        world::Water s = r;
        s.path = {{0.0, 0.0, 6.0f, 20.0f}, {second, 0.0, 6.0f, 20.0f}};
        if (second < 1500.0) s.path.push_back({1500.0, 0.0, 6.0f, 20.0f});
        WaterMeshes straight;
        straight.update(std::vector<world::Water>{s});
        const auto sv = straight.vertices();
        const auto si = straight.indices();
        GIANT_CHECK(!sv.empty());
        usize ends = 0, starts = 0;
        for (const render::WaterVertex& c : sv) {
            const double down = std::fmod(c.position.x, static_cast<double>(period));
            // (At a wrap itself: the period on one side, 0 on the other.)
            const double off = std::fabs(static_cast<double>(c.course_along) - down);
            GIANT_CHECK(off < 1e-3 || std::fabs(off - period) < 1e-3);
            if (c.course_along > period - 1e-3f) ++ends;
            if (c.course_along < 1e-3f && c.position.x > 1.0) ++starts;
        }
        // (Two wraps, a pair of corners each side of each; where a wrap is a path point both stretches have
        // their own corners there, the count the same.)
        GIANT_CHECK(ends == 4 && starts == 4);
        for (usize t = 0; t + 2 < si.size(); t += 3) {
            const float least = std::min({sv[si[t]].course_along, sv[si[t + 1]].course_along, sv[si[t + 2]].course_along});
            const float most = std::max({sv[si[t]].course_along, sv[si[t + 1]].course_along, sv[si[t + 2]].course_along});
            const double x0 = std::min({sv[si[t]].position.x, sv[si[t + 1]].position.x, sv[si[t + 2]].position.x});
            const double x1 = std::max({sv[si[t]].position.x, sv[si[t + 1]].position.x, sv[si[t + 2]].position.x});
            GIANT_CHECK(std::fabs(static_cast<double>(most - least) - (x1 - x0)) < 1e-2);
        }
    }

    // A lake's corners, a mouth's plume's and a fall's sheet's have none.
    world::Water lake;
    lake.name = "lake";
    lake.kind = world::WaterKind::lake;
    lake.level = 20.0f;
    lake.outline = {{0.0, 0.0}, {50.0, 0.0}, {50.0, 50.0}, {0.0, 50.0}};
    WaterMeshes still;
    still.update(std::vector<world::Water>{lake});
    for (const render::WaterVertex& c : still.vertices()) GIANT_CHECK(c.course_along < 0.0f);
}

GIANT_TEST("water meshes: a small fall below a great one never ends the great one's foam trail; a fall into a lake whitens the lake") {
    // 8 m wide: a 20 m fall at x 50 to 52, a 2 m fall at x 100 to 101, on to 150 and 400.
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    r.path = {{0.0, 0.0, 8.0f, 30.0f},  {50.0, 0.0, 8.0f, 30.0f},  {52.0, 0.0, 8.0f, 10.0f}, {100.0, 0.0, 8.0f, 10.0f},
              {101.0, 0.0, 8.0f, 8.0f}, {150.0, 0.0, 8.0f, 8.0f}, {400.0, 0.0, 8.0f, 8.0f}};
    WaterMeshes m;
    m.update(std::vector<world::Water>{r});
    // The white along the river at each corner drawn: no jump between corners at one place, and the
    // great fall's trail (30 m of pool, 120 m of patches from about x 56) still there past the small one's.
    std::vector<std::pair<double, float>> whites;
    for (const render::WaterVertex& c : m.vertices())
        if (c.fall_time < 0.0f) whites.push_back({c.position.x, c.rapids});
    std::sort(whites.begin(), whites.end());
    float at_145 = -1.0f, at_150 = -1.0f, at_190 = -1.0f;
    for (usize k = 0; k < whites.size(); ++k) {
        if (k > 0 && whites[k].first - whites[k - 1].first < 1e-6 && whites[k].first > 101.5)
            GIANT_CHECK(std::fabs(whites[k].second - whites[k - 1].second) < 1e-4f);
        if (k > 0 && whites[k - 1].first <= 145.0 && whites[k].first >= 145.0 && whites[k].first > whites[k - 1].first)
            at_145 = whites[k - 1].second + (whites[k].second - whites[k - 1].second) *
                                                static_cast<float>((145.0 - whites[k - 1].first) / (whites[k].first - whites[k - 1].first));
        if (std::fabs(whites[k].first - 150.0) < 1e-6) at_150 = whites[k].second;
        if (std::fabs(whites[k].first - 190.0) < 5.0) at_190 = std::max(at_190, whites[k].second);
    }
    GIANT_CHECK(at_145 > 0.15f && at_145 < 0.3f && at_150 > 0.15f && at_150 < 0.3f);
    GIANT_CHECK(std::fabs(at_145 - at_150) < 0.05f);

    // A 12 m fall whose foot (x 51) is the river's mouth: the next point lies out in a lake at its level.
    world::Water lake;
    lake.name = "lake";
    lake.kind = world::WaterKind::lake;
    lake.level = 18.0f;
    lake.outline = {{51.5, -60.0}, {200.0, -60.0}, {200.0, 60.0}, {51.5, 60.0}};
    world::Water f;
    f.name = "falls in";
    f.kind = world::WaterKind::river;
    f.flow = 2.0f;
    f.path = {{0.0, 0.0, 8.0f, 30.0f}, {50.0, 0.0, 8.0f, 30.0f}, {51.0, 0.0, 8.0f, 18.0f}, {70.0, 0.0, 8.0f, 18.0f}};
    WaterMeshes n;
    n.update(std::vector<world::Water>{lake, f});
    // All white right across where it comes down and boils (it lands 3 m out: as far as 7 m past its foot), still mostly
    // white 9 m out, where the mouth's own churn alone had all but gone.
    float near_side = 2.0f, further = 0.0f;
    usize near = 0;
    for (const render::WaterVertex& c : n.vertices()) {
        if (c.fall_time >= 0.0f || std::fabs(c.position.z) > 20.0 || std::fabs(c.position.y - 18.0) > 1e-3) continue;
        if (c.position.x > 51.0 + 1e-6 && c.position.x < 58.0) {
            near_side = std::min(near_side, c.rapids);
            ++near;
        }
        if (c.position.x > 59.0 && c.position.x < 62.0) further = std::max(further, c.rapids);
    }
    GIANT_CHECK(near > 0 && near_side == 1.0f);
    GIANT_CHECK(further > 0.6f);
    // And gone where the plume ends: no white line out on the lake.
    double furthest = 0.0;
    float at_end = 0.0f;
    for (const render::WaterVertex& c : n.vertices()) {
        if (c.fall_time >= 0.0f || std::fabs(c.position.z) > 40.0 || std::fabs(c.position.y - 18.0) > 1e-3 || c.flow_x == 0.0f) continue;
        if (c.position.x > furthest) furthest = c.position.x;
    }
    for (const render::WaterVertex& c : n.vertices())
        if (c.fall_time < 0.0f && std::fabs(c.position.y - 18.0) < 1e-3 && c.position.x > furthest + 1e-6)
            at_end = std::max(at_end, c.rapids); // (past the last corner that still flows: the plume's end, the lake)
    GIANT_CHECK(furthest > 60.0 && at_end == 0.0f);
}

GIANT_TEST("water meshes: a river running on into a lake or the sea carries its current out as a plume, spreading and fading") {
    // A lake 140 m long at level 5 (x 60 to 200); a river 6 m wide along z = 20 from x 0 to 140,
    // level 5, flowing 2 m/s, a point every 10 m from x 50: its points from x 60 lie in the lake,
    // x 50 is its mouth (the last that runs).
    world::Water lake;
    lake.name = "lake";
    lake.kind = world::WaterKind::lake;
    lake.level = 5.0f;
    lake.outline = {{60.0, -40.0}, {200.0, -40.0}, {200.0, 80.0}, {60.0, 80.0}};
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    r.flow = 2.0f;
    r.path = {{0.0, 20.0, 6.0f, 5.0f}};
    for (double x = 50.0; x <= 140.0; x += 10.0) r.path.push_back({x, 20.0, 6.0f, 5.0f});
    // At a place along the river: the middle's flow and white, the sides' flow, and how wide it is.
    struct Across {
        float middle = -1.0f, side = -1.0f, middle_white = -1.0f;
        double half = 0.0;
    };
    const auto across = [](const WaterMeshes& m, double x) {
        Across a;
        for (const render::WaterVertex& c : m.vertices()) {
            const double off = std::fabs(c.position.z - 20.0);
            if (std::fabs(c.position.x - x) > 1e-3 || off > 20.0) continue; // (the river's, not the lake's corners)
            if (off < 1e-6) {
                a.middle = std::max(a.middle, std::fabs(c.flow_x));
                a.middle_white = std::max(a.middle_white, c.rapids);
            } else {
                a.side = std::max(a.side, std::fabs(c.flow_x));
                a.half = std::max(a.half, off);
            }
        }
        return a;
    };
    WaterMeshes m;
    m.update(std::vector<world::Water>{lake, r});
    // Upstream it runs as ever; at the mouth the plume starts at the river's speed, churning white.
    GIANT_CHECK(across(m, 0.0).side == 2.0f);
    const Across mouth = across(m, 50.0);
    GIANT_CHECK(mouth.middle == 2.0f && mouth.side == 2.0f);
    // It churns white just out from the mouth (none at it: no line across the river).
    GIANT_CHECK(mouth.middle_white == 0.0f);
    float churned = 0.0f;
    for (const render::WaterVertex& c : m.vertices()) {
        if (c.position.x > 50.0 && c.position.x < 62.0 && std::fabs(c.position.z - 20.0) < 1e-6) churned = std::max(churned, c.rapids);
    }
    GIANT_CHECK(churned > 0.25f && churned <= WaterMeshes::k_churn_most);
    // The river's course runs on over the plume: every corner of the river's from its start to the plume's
    // end has its place down the course (x here: the river is straight along x from 0), so the foam's pattern
    // and the white's thinning with the speed carry on past the mouth, and nothing ends at a line across it.
    usize on_plume = 0;
    for (const render::WaterVertex& c : m.vertices()) {
        if (std::fabs(c.position.z - 20.0) > 20.0 || c.position.x < -1e-3 || c.position.x > 86.0 + 1e-3) continue;
        if (c.course_along < 0.0f) continue; // (the lake's own corners)
        GIANT_CHECK(std::fabs(static_cast<double>(c.course_along) - static_cast<double>(c.position.x)) < 0.1);
        if (c.position.x > 50.0 + 1e-3) ++on_plume;
    }
    GIANT_CHECK(on_plume >= 6);
    // Out on the lake the plume's corners have the lake's look (lit as the water they lie on: no edge where
    // the current has died away) and none rides a swell; the river's own keep the river's.
    for (const render::WaterVertex& c : m.vertices()) {
        if (std::fabs(c.position.z - 20.0) > 20.0 || c.course_along < 0.0f) continue;
        GIANT_CHECK(!c.swell);
        if (c.look == 0) GIANT_CHECK(c.thinned == 0.0f); // (the lake's, first in the scene: what lies under the river there)
        if (c.position.x > 50.0 + 1e-3) GIANT_CHECK(c.look == 0);
        if (c.position.x < 50.0 - 6.0 * WaterMeshes::k_mouth_widths - 1e-3) GIANT_CHECK(c.look == 1 && c.thinned == 0.0f);
    }
    // The river ends in no line across it at its mouth: over its last k_mouth_widths widths it thins out, all of it
    // at 0 (whole) there and at 1 (gone) at the mouth, never less on the way; and the plume begins as far up under it,
    // no wider than the river.
    {
        const double from = 50.0 - 6.0 * WaterMeshes::k_mouth_widths;
        std::vector<std::pair<double, float>> down;
        double plume_from = 1e9;
        for (const render::WaterVertex& c : m.vertices()) {
            if (std::fabs(c.position.z - 20.0) > 20.0 || c.course_along < 0.0f || c.position.x > 50.0 + 1e-3) continue;
            if (c.look == 1) {
                down.emplace_back(c.position.x, c.thinned);
            } else if (c.position.x < 50.0 - 1e-3) {
                plume_from = std::min(plume_from, static_cast<double>(c.position.x));
                GIANT_CHECK(std::fabs(c.position.z - 20.0) <= 3.0 + 1e-3 && c.flow_x == 2.0f && c.rapids == 0.0f);
            }
        }
        std::sort(down.begin(), down.end());
        GIANT_CHECK(down.size() >= 10 && down.back().second == 1.0f && std::fabs(down.back().first - 50.0) < 1e-3);
        usize part = 0;
        for (usize k = 1; k < down.size(); ++k) {
            GIANT_CHECK(down[k].second >= down[k - 1].second - 1e-6f);
            if (down[k].first <= from + 1e-3) GIANT_CHECK(down[k].second < 1e-6f);
            if (down[k].second > 0.0f && down[k].second < 1.0f) ++part;
        }
        GIANT_CHECK(part >= 6); // (three cuts of two corners between)
        GIANT_CHECK(std::fabs(plume_from - from) < 1e-3);
    }
    // A longer river, its mouth 500 m down its course: the course wraps 12 m out on the plume, which is cut
    // there (a row at the turn's end and one at its start, as the river's own wrap), every corner in the turn,
    // no triangle across it; and the pattern's lanes fan with the plume, as wide as the river at its mouth.
    {
        world::Water lake2 = lake;
        lake2.outline = {{510.0, -40.0}, {650.0, -40.0}, {650.0, 80.0}, {510.0, 80.0}};
        world::Water far = r;
        far.path = {{0.0, 20.0, 6.0f, 5.0f}};
        for (double x = 500.0; x <= 590.0; x += 10.0) far.path.push_back({x, 20.0, 6.0f, 5.0f});
        WaterMeshes w;
        w.update(std::vector<world::Water>{lake2, far});
        const auto& vs = w.vertices();
        usize at_end = 0, at_start = 0, past = 0;
        for (const render::WaterVertex& c : vs) {
            if (std::fabs(c.position.z - 20.0) > 20.0 || c.position.x < 500.0 - 1e-3 || c.course_along < 0.0f) continue;
            const double along = c.course_along, x = c.position.x;
            GIANT_CHECK(along >= 0.0 && along <= 512.0);
            GIANT_CHECK(std::fabs(along - x) < 0.1 || std::fabs(along - (x - 512.0)) < 0.1);
            GIANT_CHECK(c.course_across >= 0.0f && c.course_across <= 6.0f + 1e-3f);
            if (std::fabs(x - 512.0) < 1e-3) ++(along > 256.0 ? at_end : at_start);
            if (x > 512.0 + 1e-3) ++past;
        }
        GIANT_CHECK(at_end >= 3 && at_start >= 3 && past >= 6);
        const auto& is = w.indices();
        for (usize k = 0; k + 2 < is.size(); k += 3) {
            const render::WaterVertex* t[3] = {&vs[is[k]], &vs[is[k + 1]], &vs[is[k + 2]]};
            if (t[0]->course_along < 0.0f || t[1]->course_along < 0.0f || t[2]->course_along < 0.0f) continue;
            if (std::min({t[0]->position.x, t[1]->position.x, t[2]->position.x}) < 500.0 - 1e-3) continue; // (the long first stretch)
            const auto [lo, hi] = std::minmax({t[0]->course_along, t[1]->course_along, t[2]->course_along});
            GIANT_CHECK(hi - lo < 256.0f);
        }
    }
    float was = 2.0f;
    double was_half = mouth.half;
    for (double x = 60.0; x <= 140.0; x += 10.0) {
        const Across a = across(m, x);
        GIANT_CHECK(a.middle >= 0.0f && a.middle <= was && a.side <= a.middle && a.half >= was_half);
        was = a.middle;
        was_half = a.half;
    }
    GIANT_CHECK(across(m, 60.0).middle > 1.5f && across(m, 70.0).side < 0.1f && across(m, 70.0).middle_white < 0.1f);
    GIANT_CHECK(across(m, 90.0).middle == 0.0f && across(m, 140.0).side == 0.0f);
    GIANT_CHECK(std::fabs(across(m, 140.0).half - 3.0 * WaterMeshes::k_plume_fan) < 1e-6);
    // A lake well below it is not where it runs: it flows on to its end, no plume.
    world::Water low = lake;
    low.level = 3.0f;
    WaterMeshes m2;
    m2.update(std::vector<world::Water>{low, r});
    GIANT_CHECK(across(m2, 140.0).side == 2.0f && across(m2, 140.0).middle == -1.0f);
    // The sea at its level: a plume too.
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.level = 5.0f;
    WaterMeshes m3;
    m3.update(std::vector<world::Water>{sea, r});
    // (Every point is at the sea's level: from its last end the whole river lies in it, still all along.)
    GIANT_CHECK(across(m3, 0.0).middle == -1.0f && across(m3, 0.0).side == 0.0f);
    world::Water higher = r;
    higher.path[0].level = 8.0f;
    higher.path[1].level = 6.0f;
    WaterMeshes m4;
    m4.update(std::vector<world::Water>{sea, higher});
    GIANT_CHECK(across(m4, 0.0).side == 2.0f && across(m4, 60.0).middle > 1.5f && across(m4, 140.0).middle == 0.0f);
    // Out on the sea its corners ride the swell with the sea's look, and by one side-reach out its sides
    // are still and unwhitened: nothing ends at the plume's edge.
    {
        usize riding = 0;
        for (const render::WaterVertex& c : m4.vertices()) {
            if (c.position.x < 60.0 + 1e-3) continue;
            GIANT_CHECK(c.swell && c.look == 0);
            ++riding;
        }
        GIANT_CHECK(riding >= 6);
        // (Cut fine out there, to follow the waves: no corner more than k_plume_fine from the next along; and
        // its outermost corners past one side-reach are still and unwhitened.)
        std::vector<double> rows;
        for (const render::WaterVertex& c : m4.vertices()) {
            if (c.position.x > 60.0 + 1e-3 && std::fabs(c.position.z - 20.0) < 1e-6) rows.push_back(c.position.x);
        }
        std::sort(rows.begin(), rows.end());
        for (usize k = 1; k < rows.size(); ++k) GIANT_CHECK(rows[k] - rows[k - 1] <= WaterMeshes::k_plume_fine + 1e-6);
        for (const double x : rows) {
            if (x < 60.0 + 6.0 * WaterMeshes::k_plume_side + 1e-3) continue;
            const render::WaterVertex* outer = nullptr;
            for (const render::WaterVertex& c : m4.vertices()) {
                if (std::fabs(c.position.x - x) > 1e-6) continue;
                if (outer == nullptr || std::fabs(c.position.z - 20.0) > std::fabs(outer->position.z - 20.0)) outer = &c;
            }
            GIANT_CHECK(outer != nullptr && outer->flow_x == 0.0f && outer->flow_z == 0.0f && outer->rapids == 0.0f);
        }
        // And it ends at no line on the sea: thinned out to nothing at its sides from the mouth on (no wedge cut out
        // of the surf beside it), down its middle by k_plume_thins widths; whole in the middle of the mouth.
        std::vector<std::pair<double, float>> down;
        for (const render::WaterVertex& c : m4.vertices()) {
            const double into = c.position.x - 60.0, off = std::fabs(c.position.z - 20.0);
            if (into < -1e-3 || !c.swell) continue; // (the river's own, thinning out over it)
            double half = 0.0;
            for (const render::WaterVertex& o : m4.vertices()) {
                if (std::fabs(o.position.x - c.position.x) < 1e-6) half = std::max(half, std::fabs(o.position.z - 20.0));
            }
            if (off > half - 1e-6) GIANT_CHECK(c.thinned == 1.0f);
            if (off < 1e-6) down.emplace_back(into, c.thinned);
        }
        std::sort(down.begin(), down.end());
        GIANT_CHECK(down.size() > 10 && down.front().second < 0.2f && down.back().second == 1.0f);
        for (usize k = 1; k < down.size(); ++k) {
            GIANT_CHECK(down[k].second >= down[k - 1].second - 1e-6f);
            GIANT_CHECK((down[k].second == 1.0f) == (down[k].first >= 6.0 * WaterMeshes::k_plume_thins - 1e-3));
        }
        // A river 200 m wide: its plume reaches k_plume_most, less than k_plume_thins widths, and is gone by there.
        world::Water broad = higher;
        for (world::RiverPoint& p : broad.path) p.width = 200.0f;
        WaterMeshes wide;
        wide.update(std::vector<world::Water>{sea, broad});
        double furthest = 0.0;
        for (const render::WaterVertex& c : wide.vertices()) furthest = std::max(furthest, c.position.x);
        GIANT_CHECK(furthest > 200.0);
        for (const render::WaterVertex& c : wide.vertices()) {
            if (c.position.x > furthest - 1e-3) GIANT_CHECK(c.thinned > 0.999f);
        }
    }
    // A river that ends 10 m into the lake (as the recipe's do): its plume runs on past its end
    // to its reach, 36 m out, still slowing steadily.
    world::Water short_run = r;
    short_run.path.resize(3); // x 0, 50, 60
    WaterMeshes m5;
    m5.update(std::vector<world::Water>{lake, short_run});
    GIANT_CHECK(across(m5, 60.0).middle > 1.5f && across(m5, 86.0).middle == 0.0f && across(m5, 86.0).side == 0.0f);
    float tail_most = 0.0f;
    for (const render::WaterVertex& c : m5.vertices()) {
        if (c.position.x > 61.0 && c.position.x < 85.0 && std::fabs(c.position.z - 20.0) < 1e-6) tail_most = std::max(tail_most, c.flow_x);
    }
    GIANT_CHECK(tail_most > 0.1f && tail_most < 1.6f);
    // Leaving a lake at its first end (the same river turned round, flowing out of the lake
    // westwards): drawn towards its mouth at x 50, no white where it leaves.
    world::Water out = r;
    std::reverse(out.path.begin(), out.path.end());
    WaterMeshes m6;
    m6.update(std::vector<world::Water>{lake, out});
    const Across leaving = across(m6, 60.0);
    GIANT_CHECK(leaving.middle > 1.5f && leaving.middle_white == 0.0f && across(m6, 140.0).middle == 0.0f);
    for (const render::WaterVertex& c : m6.vertices()) GIANT_CHECK(c.flow_x <= 0.0f && c.rapids == 0.0f);
    // A fall into the lake: drawn as a fall (its own slope, white), the plume from its foot.
    world::Water fall = r;
    fall.path[1].level = 9.0f; // x 50 at 9 m, x 60 in the lake at 5
    fall.path[0].level = 9.0f;
    WaterMeshes m7;
    m7.update(std::vector<world::Water>{lake, fall});
    bool sloped = false;
    for (const render::WaterVertex& c : m7.vertices()) sloped = sloped || (c.slope_x < -0.1f && c.rapids == 1.0f);
    GIANT_CHECK(sloped && across(m7, 60.0).middle == 2.0f && across(m7, 70.0).middle > 1.5f);
    // The lake moved away: the river is cut again, flowing to its end.
    world::Water away = lake;
    for (world::WaterPoint& p : away.outline) p.x += 300.0;
    m.update(std::vector<world::Water>{away, r});
    GIANT_CHECK(across(m, 140.0).side == 2.0f);
}

// How much of what lies under a scene's water shows through at a place, its triangles laid over each other in the
// order they are drawn (1: no water there), and how much of the topmost water is of look `look`.
struct Laid {
    double open = 1.0;
    double lowest = 1e9; // its lowest surface there
    double share[4] = {};
};
Laid laid_at(const WaterMeshes& m, double x, double z) {
    Laid out;
    const auto& vs = m.vertices();
    const auto& is = m.indices();
    for (usize k = 0; k + 2 < is.size(); k += 3) {
        const render::WaterVertex &a = vs[is[k]], &b = vs[is[k + 1]], &c = vs[is[k + 2]];
        const double area = (b.position.x - a.position.x) * (c.position.z - a.position.z) - (c.position.x - a.position.x) * (b.position.z - a.position.z);
        if (std::fabs(area) < 1e-9) continue;
        const double v = ((x - a.position.x) * (c.position.z - a.position.z) - (c.position.x - a.position.x) * (z - a.position.z)) / area;
        const double w = ((b.position.x - a.position.x) * (z - a.position.z) - (x - a.position.x) * (b.position.z - a.position.z)) / area;
        if (v < 0.0 || w < 0.0 || v + w > 1.0) continue;
        const double shown = 1.0 - (a.thinned * (1.0 - v - w) + b.thinned * v + c.thinned * w);
        out.open *= 1.0 - shown;
        out.lowest = std::min(out.lowest, a.position.y * (1.0 - v - w) + b.position.y * v + c.position.y * w);
        for (double& s : out.share) s *= 1.0 - shown;
        if (a.look < 4) out.share[a.look] += shown;
    }
    return out;
}

GIANT_TEST("water meshes: a river's mouth leaves no hole and no line, however it bends, falls short or runs between two waters") {
    const auto still = [](world::WaterKind kind, float level, double x0, double z0, double x1, double z1) {
        world::Water w;
        w.name = "still";
        w.kind = kind;
        w.level = level;
        if (kind != world::WaterKind::sea) w.outline = {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}};
        return w;
    };
    const auto river = [](std::vector<world::RiverPoint> path) {
        world::Water r;
        r.name = "river";
        r.kind = world::WaterKind::river;
        r.flow = 2.0f;
        r.path = std::move(path);
        return r;
    };
    constexpr auto sea = world::WaterKind::sea, lake = world::WaterKind::lake;
    // Down to a sea well under its mouth: covered from bank to bank as long as it runs over the sea's level.
    {
        WaterMeshes m;
        m.update(std::vector<world::Water>{still(sea, 0.0f, 0, 0, 0, 0), river({{0, 0, 10, 0.8f}, {60, 0, 10, 0.75f}, {100, 0, 10, 0.0f}, {140, 0, 10, 0.0f}})});
        for (double x = 1.0; x < 91.0; x += 0.77)
            for (const double z : {-4.9, -3.0, 0.1, 4.0, 4.9}) GIANT_CHECK(laid_at(m, x, z).open < 1e-3);
        GIANT_CHECK(laid_at(m, 99.9, 10.0).open > 0.9); // (the sea's own there: gone at the plume's sides)
        // The river's look goes over to the sea's bit by bit: nowhere a jump.
        double was = laid_at(m, 20.05, 0.1).share[1];
        GIANT_CHECK(was > 0.99);
        for (double x = 20.55; x < 90.0; x += 0.5) {
            const double now = laid_at(m, x, 0.1).share[1];
            GIANT_CHECK(std::fabs(now - was) < 0.12);
            was = now;
        }
        GIANT_CHECK(was < 1e-3);
    }
    // All of a still water's own surface there is drawn before any of the river, whose points lie close over the mouth:
    // riding the sea's swell, a stretch's would stand over the end of the stretch before it.
    for (const auto kind : {sea, lake}) {
        std::vector<world::RiverPoint> path;
        for (double x = 0.0; x <= 140.0; x += 4.0) path.push_back({x, 0, 10, static_cast<float>(std::clamp((100.0 - x) * 0.01, 0.0, 0.5))});
        WaterMeshes m;
        m.update(std::vector<world::Water>{still(kind, 0.0f, 100, -300, 700, 300), river(path)});
        bool river_yet = false;
        usize under = 0, late = 0;
        const auto& is = m.indices();
        for (usize k = 0; k + 2 < is.size(); k += 3) {
            const render::WaterVertex& v = m.vertices()[is[k]];
            if (v.course_along < 0.0f) continue;
            if (v.look == 1) {
                river_yet = true;
            } else {
                ++under;
                if (river_yet) ++late;
            }
        }
        GIANT_CHECK(river_yet && under > 20 && late == 0);
    }
    // Bending just over its mouth, and at it: as covered as the river alone, bank to bank.
    for (const bool at_mouth : {false, true}) {
        std::vector<world::RiverPoint> path{{0, 50, 10, 5}, {60, 50, 10, 5}, {60, 56, 10, 5}, {60, 75, 10, 5}};
        if (at_mouth) path.erase(path.begin() + 2);
        const world::Water r = river(path);
        WaterMeshes m, alone;
        m.update(std::vector<world::Water>{still(lake, 5.0f, 40, 60, 80, 200), r});
        alone.update(std::vector<world::Water>{r});
        usize covered = 0;
        for (double x = 40.3; x < 72.0; x += 0.5)
            for (double z = 40.3; z < 59.0; z += 0.5) {
                if (laid_at(alone, x, z).open > 1e-6) continue;
                ++covered;
                GIANT_CHECK(laid_at(m, x, z).open < 1e-3);
            }
        GIANT_CHECK(covered > 500);
    }
    // Eight metres of river between a lake and the sea or another lake, in several points and in one stretch: each
    // water's look goes over into the next with no jump, and none reaches over the other's mouth.
    for (const bool one : {false, true}) {
        std::vector<world::RiverPoint> path{{-30, 0, 10, 5}, {-4, 0, 10, 5}, {0, 0, 10, 5}, {4, 0, 10, 5}, {30, 0, 10, 5}};
        if (one) path.erase(path.begin() + 2);
        world::Water from = still(lake, 5.0f, -60, -40, -6, 40), to = still(lake, 5.0f, 6, -40, 60, 40);
        to.name = "next"; // (a look of its own)
        WaterMeshes m;
        m.update(std::vector<world::Water>{from, to, river(path)});
        double was0 = laid_at(m, -9.95, 0.1).share[0], most_river = 0.0;
        GIANT_CHECK(was0 > 0.99);
        for (double x = -9.75; x < 10.0; x += 0.2) {
            const Laid l = laid_at(m, x, 0.1);
            GIANT_CHECK(l.open < 1e-3 && std::fabs(l.share[0] - was0) < 0.12);
            was0 = l.share[0];
            most_river = std::max(most_river, l.share[2]);
            if (x > 4.0) GIANT_CHECK(l.share[0] < 1e-3);
            if (x < -4.0) GIANT_CHECK(l.share[1] < 1e-3);
        }
        GIANT_CHECK(most_river > 0.95 && was0 < 1e-3);
    }
    // Three hundred rivers of any width, bend and drop into a sea or a lake: wherever the river alone would cover
    // its bed, over the still water's level, the two of them do.
    std::mt19937 rng(641);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * (static_cast<double>(rng() % 100000u) / 99999.0); };
    usize looked = 0, holes = 0;
    for (int k = 0; k < 300; ++k) {
        const bool at_sea = k % 2 == 0;
        std::vector<world::RiverPoint> path;
        double x = 0.0, z = 0.0, way = any(-0.6, 0.6), level = any(0.0, 6.0);
        const double width = any(2.0, 40.0);
        for (const usize points = 4 + rng() % 8u; path.size() < points;) {
            path.push_back({x, z, static_cast<float>(width * any(0.8, 1.2)), static_cast<float>(level)});
            const double step = any(1.0, 30.0);
            way = std::clamp(way + any(-0.7, 0.7), -1.2, 1.2);
            x += step * std::cos(way);
            z += step * std::sin(way);
            level = std::max(level - any(0.0, 1.2), 0.0);
        }
        for (int out = 0; out < 3; ++out) path.push_back({x += 10.0, z, static_cast<float>(width), 0.0f});
        const double shore = path[path.size() - 3].x - 3.0;
        const world::Water r = river(path);
        WaterMeshes m, alone;
        m.update(std::vector<world::Water>{at_sea ? still(sea, 0.0f, 0, 0, 0, 0) : still(lake, 0.0f, shore, -900.0, shore + 900.0, 900.0), r});
        alone.update(std::vector<world::Water>{r});
        for (const render::WaterVertex& v : m.vertices()) GIANT_CHECK(v.thinned >= 0.0f && v.thinned <= 1.0f && std::isfinite(v.position.y));
        GIANT_CHECK(m.vertices().size() < 20000);
        for (usize q = 0; q + 1 < path.size(); ++q)
            for (double t = 0.05; t < 1.0; t += 0.15)
                for (const double side : {-0.45, -0.2, 0.0, 0.3, 0.45}) {
                    const double dx = path[q + 1].x - path[q].x, dz = path[q + 1].z - path[q].z, len = std::hypot(dx, dz);
                    const double at_x = path[q].x + dx * t - dz / len * side * width, at_z = path[q].z + dz * t + dx / len * side * width;
                    if (!at_sea && at_x > shore) continue;
                    const Laid river_there = laid_at(alone, at_x, at_z);
                    const double over = river_there.lowest;
                    if (river_there.open > 1e-6 || (at_sea && over < 2.0 * WaterMeshes::k_mouth_over)) continue;
                    ++looked;
                    if (laid_at(m, at_x, at_z).open > 0.02) ++holes;
                }
    }
    // (A river far wider than its last steps are long turns its banks back over the shore: a handful there.)
    GIANT_CHECK(looked > 5000 && holes * 2000 < looked);
}

GIANT_TEST("water meshes: a river meets the still water it ends in by itself, whatever its levels and whichever was made first") {
    std::mt19937 rng(641);
    const auto real = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    const auto drawn = [](const std::vector<world::Water>& water) {
        WaterMeshes m;
        m.update(water, [](double, double) { return std::optional<double>(-20.0); });
        std::vector<double> places;
        for (const render::WaterVertex& v : m.vertices()) places.insert(places.end(), {v.position.x, v.position.y, v.position.z, static_cast<double>(v.flow_x)});
        return places;
    };
    const WaterMeshes::Ground deep = [](double, double) { return std::optional<double>(-20.0); };
    usize under = 0, over = 0, hidden = 0;
    for (u32 round = 0; round < 400; ++round) {
        world::Water river;
        river.name = "river";
        river.kind = world::WaterKind::river;
        river.flow = static_cast<float>(real(0.2, 4.0));
        double x = 0.0, z = 0.0, level = real(-1.0, 6.0);
        const usize n = 2 + round % 23;
        for (usize i = 0; i < n; ++i) {
            river.path.push_back({x, z, static_cast<float>(real(1.0, 30.0)), static_cast<float>(level)});
            x += real(0.5, 30.0);
            z += real(-8.0, 8.0);
            level -= round % 5 == 0 && i % 4 == 0 ? 0.0 : real(0.0, 1.5);
        }
        const bool sea = round % 2 == 0;
        world::Water still = lake({{-50, -900}, {900, -900}, {900, 900}, {-50, 900}}, 0.0f);
        still.name = "still";
        if (sea) {
            still.kind = world::WaterKind::sea;
            still.outline.clear();
        }
        const std::vector<world::Water> after{river, still}, before{still, river};
        const auto met = WaterMeshes::meet_still(after, deep), met_before = WaterMeshes::meet_still(before, deep);
        GIANT_CHECK(met.has_value() == met_before.has_value());
        const float end = river.path.back().level;
        if (std::fabs(end) <= 0.25f || end > WaterMeshes::k_meet_over) {
            GIANT_CHECK(!met); // (it meets it already, or stands well over it)
            continue;
        }
        GIANT_CHECK(met && (*met)[0].path == (*met_before)[1].path && (*met)[1] == still);
        if (!met) continue;
        GIANT_CHECK(!WaterMeshes::meet_still(*met, deep)); // (and once is enough)
        const world::Water& m = (*met)[0];
        if (m.path.empty()) {
            GIANT_CHECK(river.path.front().level < 0.05f || (sea && river.path[1].level < 0.05f));
            ++hidden;
            continue;
        }
        end > 0.0f ? ++over : ++under;
        GIANT_CHECK(m.path.size() >= 2 && m.path.back().level == 0.0f);
        bool same_above = true, never_under = true, on_its_way = true;
        for (usize i = 0; i < m.path.size(); ++i) {
            never_under = never_under && m.path[i].level >= 0.0f;
            on_its_way = on_its_way && (i == 0 || m.path[i].x > m.path[i - 1].x);
            if (m.path[i].level > 0.0f && !(end > 0.0f && i + 2 == m.path.size())) same_above = same_above && m.path[i] == river.path[i]; // (but where it starts down)
        }
        GIANT_CHECK(same_above && never_under && on_its_way);
        // Into the sea it ends where it came down to it; into the lake it runs on to its own end.
        const world::RiverPoint last = m.path.back();
        if (end < 0.0f && sea) {
            usize k = 0;
            while (river.path[k].level >= 0.0f) ++k;
            const world::RiverPoint &a = river.path[k - 1], &b = river.path[k];
            const double t = static_cast<double>(a.level) / (static_cast<double>(a.level) - b.level);
            GIANT_CHECK(std::hypot(last.x - (a.x + (b.x - a.x) * t), last.z - (a.z + (b.z - a.z) * t)) < 0.06);
        } else {
            GIANT_CHECK(last.x == river.path.back().x && last.z == river.path.back().z);
        }
        // Drawn just as the same river given those levels by hand is.
        if (round % 8 < 2) GIANT_CHECK(drawn(after) == drawn(*met) && !drawn(after).empty());
    }
    std::printf("    met: %zu ran on under the still water, %zu ended over it, %zu lay all under it\n", under, over, hidden);
    GIANT_CHECK(under > 100 && over > 10 && hidden > 10);

    // One river, by its levels 10 m apart, and what it is given to meet.
    const auto river_of = [](std::string name, std::vector<float> levels, double z = 0.0) {
        world::Water r;
        r.name = std::move(name);
        r.kind = world::WaterKind::river;
        r.flow = 1.0f;
        for (usize i = 0; i < levels.size(); ++i) r.path.push_back({10.0 * static_cast<double>(i), z, 4.0f, levels[i]});
        return r;
    };
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    const auto lake_at = [](double x0, double x1, float level) { return lake({{x0, -50}, {x1, -50}, {x1, 50}, {x0, 50}}, level); };
    // A lake beside its end, a hidden one and a river well over the water: left alone. Of two at its end, the higher.
    GIANT_CHECK(!WaterMeshes::meet_still(std::vector{river_of("r", {3, 2, -1}), lake_at(25, 60, 0.0f)}, deep));
    world::Water unseen = lake_at(15, 60, 0.0f);
    unseen.visible = false;
    GIANT_CHECK(!WaterMeshes::meet_still(std::vector{river_of("r", {3, 2, -1}), unseen}, deep));
    GIANT_CHECK(!WaterMeshes::meet_still(std::vector{river_of("r", {5, 4, 3}), lake_at(15, 60, 0.0f), sea}, deep));
    const auto two = WaterMeshes::meet_still(std::vector{river_of("r", {3, 2, -1}), sea, lake_at(15, 60, 1.0f)}, deep);
    GIANT_CHECK(two && (*two)[0].path.back().level == 1.0f && (*two)[0].path.size() == 4);
    // Just over the sea: down to it only where the ground is under it, and never where it ends in another river.
    const std::vector<world::Water> shore{river_of("r", {3, 2, 0.8f}), sea};
    GIANT_CHECK(WaterMeshes::meet_still(shore, deep) && !WaterMeshes::meet_still(shore));
    GIANT_CHECK(!WaterMeshes::meet_still(shore, [](double, double) { return std::optional<double>(0.4); }));
    world::Water into = river_of("main", {0.9f, 0.8f, 0.7f, 0.0f});
    for (usize i = 0; i < into.path.size(); ++i) into.path[i] = {20.0, 20.0 * static_cast<double>(i) - 20.0, 6.0f, into.path[i].level};
    GIANT_CHECK(!WaterMeshes::meet_still(std::vector{shore[0], into, sea}, deep));
    // A river a little under a lake all the way stands at its level, not gone; far under one that does not cover it, left.
    const auto held = WaterMeshes::meet_still(std::vector{river_of("r", {-0.3f, -0.4f, -0.5f}), lake_at(15, 60, 0.0f)});
    GIANT_CHECK(held && (*held)[0].path.size() == 3 && (*held)[0].path.front().level == 0.0f);
    GIANT_CHECK(!WaterMeshes::meet_still(std::vector{river_of("r", {-3, -4, -5}), lake_at(15, 60, 0.0f)}));
    // A sheer fall into the sea keeps its lip.
    world::Water sheer = river_of("r", {21, 20, -2});
    sheer.path[2].x = 10.04;
    const auto fell = WaterMeshes::meet_still(std::vector{sheer, sea});
    GIANT_CHECK(fell && (*fell)[0].path.size() == 3 && (*fell)[0].path[1].level == 20.0f && (*fell)[0].path[2].level == 0.0f);
    // Rivers all under the sea draw nothing, yet looks still count as the scene's bodies do (the live water's: WaterWake).
    world::Water murky = lake_at(100, 200, 4.0f);
    murky.turbidity = 0.7f;
    WaterMeshes with;
    with.update(std::vector{river_of("sunk", {-1, -2, -3}), murky, sea}, deep);
    GIANT_CHECK(with.looks().size() == 3 && with.met()[0].path.empty() && with.vertices().size() == 4);
    GIANT_CHECK(std::ranges::all_of(with.vertices(), [](const render::WaterVertex& v) { return (v.look & 0xffu) == 1u; }));
    // No fall under the sea: a cliff that goes on down under it is a fall as far as its level.
    const auto falls = WaterMeshes::meet_still(std::vector{river_of("r", {12, 11.9f, -8, -8.1f}), sea});
    GIANT_CHECK(falls && WaterMeshes::fall_sheets(*falls, (*falls)[0]).size() == 1);
    GIANT_CHECK(WaterMeshes::fall_sheets(*falls, (*falls)[0]).front().rows.back().y > -0.5);
}

GIANT_TEST("water meshes: a river narrows bit by bit where its banks hide it, never over lower ground or at a waterfall") {
    using Path = std::vector<world::RiverPoint>;
    const auto width_at = [](const Path& p, double x) {
        for (usize q = 0; q + 1 < p.size(); ++q) {
            if (x < p[q].x || x > p[q + 1].x) continue;
            const double t = p[q + 1].x > p[q].x ? (x - p[q].x) / (p[q + 1].x - p[q].x) : 0.0;
            return static_cast<double>(p[q].width) + (static_cast<double>(p[q + 1].width) - p[q].width) * t;
        }
        return -1.0;
    };
    const auto steepest = [](const Path& p) {
        double most = 0.0;
        for (usize q = 0; q + 1 < p.size(); ++q)
            most = std::max(most, std::fabs(static_cast<double>(p[q + 1].width) - p[q].width) / std::max(p[q + 1].x - p[q].x, 1e-3));
        return most;
    };
    // The sandbox's: 11 m a metre short of the lake, 19 in it, high banks either side; and the other way about.
    const WaterMeshes::Ground high = [](double, double) { return std::optional<double>(50.0); };
    for (const bool into : {true, false}) {
        Path p;
        for (int x = 0; x <= 60; ++x) p.push_back({static_cast<double>(x), 0.0, (into ? x >= 41 : x <= 19) ? 19.0f : 11.0f, 10.0f});
        const Path was = p;
        GIANT_CHECK(steepest(was) > 7.9 && WaterMeshes::ease_widths(p, high) && steepest(p) < WaterMeshes::k_width_ease + 1e-3);
        GIANT_CHECK(std::fabs(width_at(p, into ? 31.0 : 29.0) - (19.0 - 10.0 * WaterMeshes::k_width_ease)) < 0.01);
        GIANT_CHECK(width_at(p, into ? 10.0 : 50.0) == 11.0);
        Path again = p;
        GIANT_CHECK(!WaterMeshes::ease_widths(again, high));
        // No ground known, or none over the water: left as it is.
        again = was;
        GIANT_CHECK(!WaterMeshes::ease_widths(again, {}) && !WaterMeshes::ease_widths(again, [](double, double) { return std::optional<double>(9.0); }));
        // One low bank, either side: left too.
        for (const double side : {-1.0, 1.0})
            GIANT_CHECK(!WaterMeshes::ease_widths(again, [side](double, double z) { return std::optional<double>(z * side > 0.0 ? 9.0 : 50.0); }));
        // A bank with low ground behind it, 7 m out from the middle: no wider than that.
        const auto levee = [](double, double z) { return std::optional<double>(std::fabs(z) > 7.0 ? 9.0 : 50.0); };
        GIANT_CHECK(WaterMeshes::ease_widths(again, levee));
        for (int x = into ? 0 : 20; x <= (into ? 40 : 60); ++x) GIANT_CHECK(width_at(again, x) <= 14.0 + 1e-3);
        GIANT_CHECK(std::fabs(width_at(again, into ? 40.0 : 20.0) - 14.0) < 0.51);
        // Drawn so by the scene's own update, and the scene's river left as it was.
        world::Water r;
        r.name = "beck";
        r.kind = world::WaterKind::river;
        r.flow = 1.0f;
        r.path = was;
        const std::vector<world::Water> scene{r};
        WaterMeshes m;
        m.update(scene, high);
        GIANT_CHECK(m.laid().size() == 1 && steepest(m.laid()[0].path) < WaterMeshes::k_width_ease + 1e-3);
        GIANT_CHECK(m.met()[0].path == was);
        // The ground dug away, it is laid as it is again (within a few frames), and eased when it is back; the same
        // ground again and again lays nothing.
        const auto frames = [&](const WaterMeshes::Ground& ground) {
            const u64 before = m.version();
            for (int f = 0; f < 8; ++f) m.update(scene, ground);
            return m.version() != before;
        };
        GIANT_CHECK(!frames(high));
        GIANT_CHECK(frames([](double, double) { return std::optional<double>(0.0); }) && m.laid()[0].path == was);
        GIANT_CHECK(frames(high) && steepest(m.laid()[0].path) < WaterMeshes::k_width_ease + 1e-3);
        GIANT_CHECK(!frames([](double, double) { return std::optional<double>(49.0); }));
        GIANT_CHECK(scene[0].path.size() == was.size());
    }
    // A waterfall just before the wide water keeps its width from its lip to past where its sheet comes down, the sheet
    // its own, and nothing above it widens.
    {
        world::Water r;
        r.name = "force";
        r.kind = world::WaterKind::river;
        r.flow = 3.0f;
        for (int x = 0; x <= 90; ++x) r.path.push_back({static_cast<double>(x), 0.0, x >= 71 ? 19.0f : 11.0f, x < 36 ? 20.0f : 10.0f});
        world::Water wide = r;
        GIANT_CHECK(WaterMeshes::ease_widths(wide.path, high));
        for (const double x : {20.0, 35.0, 36.0, 40.0, 46.0}) GIANT_CHECK(width_at(wide.path, x) == 11.0);
        GIANT_CHECK(width_at(wide.path, 65.0) > 12.0);
        const auto own = WaterMeshes::fall_sheets(r, false), now = WaterMeshes::fall_sheets(wide, false);
        GIANT_CHECK(own.size() == 1 && now.size() == 1 && own[0].rows.size() == now[0].rows.size());
        for (usize k = 0; k < std::min(own[0].rows.size(), now[0].rows.size()); ++k) GIANT_CHECK(own[0].rows[k].half == now[0].rows[k].half);
    }
    // Falls in two drops, and on to a slope, at any flow, narrow or wide water before or behind: their sheets are as wide
    // as they were.
    for (const float flow : {1.0f, 3.0f, 6.2f, 8.0f}) {
        for (const int apart : {0, 1, 2, 4}) {
            for (const float slope : {0.0f, 0.1f, 0.3f}) {
                for (int far = 8; far <= 40; far += 2) {
                    world::Water r;
                    r.name = "linn";
                    r.kind = world::WaterKind::river;
                    r.flow = flow;
                    float level = 60.0f;
                    for (int x = 0; x <= 120; ++x) {
                        if (x == 60 || (apart > 0 && x == 60 + apart)) level -= 10.0f;
                        else if (x > 60 + apart) level -= slope;
                        r.path.push_back({static_cast<double>(x), 0.0, x >= 60 + far || x <= 60 - far ? 25.0f : 11.0f, level});
                    }
                    world::Water wide = r;
                    WaterMeshes::ease_widths(wide.path, [](double, double) { return std::optional<double>(100.0); });
                    const auto own = WaterMeshes::fall_sheets(r, false), now = WaterMeshes::fall_sheets(wide, false);
                    GIANT_CHECK(!own.empty() && own.size() == now.size());
                    for (usize f = 0; f < std::min(own.size(), now.size()); ++f) {
                        GIANT_CHECK(own[f].rows.size() == now[f].rows.size());
                        for (usize k = 0; k < std::min(own[f].rows.size(), now[f].rows.size()); ++k) GIANT_CHECK(own[f].rows[k].half == now[f].rows[k].half);
                    }
                }
            }
        }
    }
    // Round a bend over pits anywhere beside it: what is drawn of it covers none it did not, but at a pit's very rim.
    {
        const auto covers = [](const WaterMeshes& m, double x, double z) {
            const auto& v = m.vertices();
            const auto& t = m.indices();
            for (usize k = 0; k + 2 < t.size(); k += 3) {
                const auto side = [&](u32 a, u32 b) {
                    return (static_cast<double>(v[b].position.x) - v[a].position.x) * (z - v[a].position.z) -
                           (static_cast<double>(v[b].position.z) - v[a].position.z) * (x - v[a].position.x);
                };
                const double a = side(t[k], t[k + 1]), b = side(t[k + 1], t[k + 2]), c = side(t[k + 2], t[k]);
                if ((a > 0.0 && b > 0.0 && c > 0.0) || (a < 0.0 && b < 0.0 && c < 0.0)) return true;
            }
            return false;
        };
        std::mt19937 dice(90);
        const auto roll = [&](double lo, double hi) { return lo + (hi - lo) * (static_cast<double>(dice() % 100000u) / 99999.0); };
        usize laid = 0;
        for (int round = 0; round < 120; ++round) {
            const double turn = roll(-1.7, 1.7);
            world::Water r;
            r.name = "bend";
            r.kind = world::WaterKind::river;
            r.flow = 1.0f;
            const int widens = static_cast<int>(roll(1.0, 25.0));
            for (int k = -30; k <= 30; ++k) {
                const double x = k < 0 ? k : k * std::cos(turn), z = k < 0 ? 0.0 : k * std::sin(turn);
                r.path.push_back({x, z, k >= widens ? 25.0f : 11.0f, 10.0f});
            }
            const double px = roll(-12.0, 14.0), pz = roll(-16.0, 16.0), radius = roll(1.0, 4.0);
            const WaterMeshes::Ground pit = [&](double x, double z) { return std::optional<double>(std::hypot(x - px, z - pz) < radius ? 0.0 : 50.0); };
            WaterMeshes own, now;
            own.update(std::vector<world::Water>{r});
            now.update(std::vector<world::Water>{r}, pit);
            laid += now.laid()[0].path != r.path ? 1u : 0u;
            for (double x = -radius + 0.7; x <= radius - 0.7; x += 0.3) {
                for (double z = -radius + 0.7; z <= radius - 0.7; z += 0.3) {
                    if (std::hypot(x, z) > radius - 0.7) continue;
                    if (covers(now, px + x, pz + z)) GIANT_CHECK(covers(own, px + x, pz + z));
                }
            }
        }
        std::printf("    bends: %zu of 120 eased\n", laid);
        GIANT_CHECK(laid > 60);
        // Ground given or taken away: laid anew.
        world::Water r;
        r.name = "beck";
        r.kind = world::WaterKind::river;
        r.flow = 1.0f;
        for (int x = 0; x <= 60; ++x) r.path.push_back({static_cast<double>(x), 0.0, x >= 41 ? 19.0f : 11.0f, 10.0f});
        const std::vector<world::Water> scene{r};
        WaterMeshes m;
        m.update(scene);
        GIANT_CHECK(m.laid()[0].path == r.path);
        m.update(scene, high);
        GIANT_CHECK(m.laid()[0].path != r.path);
        m.update(scene);
        GIANT_CHECK(m.laid()[0].path == r.path);
    }
    std::mt19937 rng(658);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * (static_cast<double>(rng() % 100000u) / 99999.0); };
    // As many points as a river may have: eased as far as there is room, none lost; and a huge step looks no further
    // than k_ease_most.
    {
        Path p;
        for (usize k = 0; k + 10 < world::k_max_water_points; ++k) p.push_back({1.5 * static_cast<double>(k), 0.0, k % 40 < 5 ? 19.0f : 11.0f, 10.0f});
        const usize had = p.size();
        for (int round = 0; round < 40; ++round) { // (and between banks cut at random)
            Path q(p.begin(), p.end() - static_cast<std::ptrdiff_t>(any(0.0, 60.0)));
            const usize was = q.size();
            std::array<double, 64> out{};
            for (double& o : out) o = any(3.0, 14.0);
            WaterMeshes::ease_widths(q, [&](double x, double z) {
                return std::optional<double>(std::fabs(z) < out[static_cast<usize>(std::max(x, 0.0)) % 64] ? 50.0 : 0.0);
            });
            GIANT_CHECK(q.size() >= was && q.size() <= world::k_max_water_points);
        }
        GIANT_CHECK(WaterMeshes::ease_widths(p, high) && p.size() >= had && p.size() <= world::k_max_water_points);
        Path huge{{0.0, 0.0, 2000.0f, 10.0f}, {1.0, 0.0, 2.0f, 10.0f}, {500.0, 0.0, 2.0f, 10.0f}};
        usize looks = 0;
        GIANT_CHECK(WaterMeshes::ease_widths(huge, [&](double, double) {
            ++looks;
            return std::optional<double>(50.0);
        }));
        GIANT_CHECK(looks < 20000 && width_at(huge, 1.0) <= 2.0 + WaterMeshes::k_ease_most + 1e-3);
    }
    // Four hundred rivers of sudden widths, between banks high here and low there: never narrower than it was, never
    // over low ground, its places and levels its own, and nothing more to do the second time.
    usize eased = 0, wider = 0;
    for (int round = 0; round < 400; ++round) {
        Path p;
        double x = 0.0, level = 40.0;
        double width = any(3.0, 25.0);
        while (p.size() < 30) {
            p.push_back({x, 0.0, static_cast<float>(width), static_cast<float>(level)});
            x += any(0.0, 1.0) < 0.5 ? 1.0 : any(0.5, 12.0);
            if (any(0.0, 1.0) < 0.2) width = any(3.0, 25.0);
            level -= any(0.0, 1.0) < 0.05 ? 3.0 : any(0.0, 0.05);
        }
        std::array<double, 80> bank{}; // how far out the high bank reaches, every 5 m, each side
        for (double& out : bank) out = any(0.0, 1.0) < 0.5 ? 30.0 : any(1.0, 14.0);
        const auto reach = [&](double at, double z) { return bank[std::min<usize>(static_cast<usize>(std::max(at, 0.0) / 5.0), 39) + (z > 0.0 ? 40 : 0)]; };
        const auto ground = [&](double gx, double gz) { return std::optional<double>(std::fabs(gz) <= reach(gx, gz) ? 100.0 : 0.0); };
        const Path was = p;
        const bool did = WaterMeshes::ease_widths(p, ground);
        eased += did ? 1 : 0;
        GIANT_CHECK(did || p.size() == was.size());
        for (usize q = 0; q + 1 < p.size(); ++q) GIANT_CHECK(p[q + 1].x > p[q].x && p[q + 1].level <= p[q].level + 1e-4f && std::isfinite(p[q].width));
        for (double at = 0.0; at < was.back().x; at += 0.25) {
            const double before = width_at(was, at), now = width_at(p, at);
            GIANT_CHECK(now >= before - 1e-3);
            if (now < before + 1e-3) continue;
            ++wider;
            // (Looked at every metre at most: nearer than that to where a bank changes it may be either's.)
            const double most = 2.0 * std::max({std::min(reach(at - 1.0, 1.0), reach(at - 1.0, -1.0)), std::min(reach(at, 1.0), reach(at, -1.0)),
                                                std::min(reach(at + 1.0, 1.0), reach(at + 1.0, -1.0))});
            // (Nor within a metre of where the river itself was as wide over low ground.)
            double by = std::max({before, width_at(was, at - 1.0), width_at(was, at + 1.0)});
            for (const world::RiverPoint& q : was)
                if (std::fabs(q.x - at) <= 1.0) by = std::max(by, static_cast<double>(q.width));
            GIANT_CHECK(now <= std::max(most, by) + 1e-3);
        }
    }
    std::printf("    eased: %zu of 400 rivers, wider at %zu places\n", eased, wider);
    GIANT_CHECK(eased > 200 && wider > 1000);
}

GIANT_TEST("water meshes: a step's lip bows down the river unevenly, no row past the next, over any steps") {
    std::mt19937 rng(16);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * (static_cast<double>(rng() % 100000u) / 99999.0); };
    double most = 0.0, uneven = 0.0;
    for (int k = 0; k < 200; ++k) {
        world::Water r;
        r.name = "river";
        r.kind = world::WaterKind::river;
        r.flow = 2.0f;
        const float width = static_cast<float>(any(1.0, 40.0));
        double x = 0.0, level = 60.0;
        for (int q = 0; q < 60; ++q) {
            r.path.push_back({x, 0.0, width, static_cast<float>(level)});
            const bool step = q % 2 == 1;
            const double run = step ? any(0.05, 6.0) : any(0.05, 15.0);
            level -= step ? any(0.0, 1.4) : any(0.0, 0.02);
            x += run;
        }
        WaterMeshes m;
        m.update(std::vector<world::Water>{r});
        const auto& vs = m.vertices();
        const auto& is = m.indices();
        GIANT_CHECK(is.size() >= 300 && vs.size() < 20000);
        for (usize t = 0; t + 2 < is.size(); t += 3) {
            const render::WaterVertex &a = vs[is[t]], &b = vs[is[t + 1]], &c = vs[is[t + 2]];
            if (a.fall_time >= 0.0f) continue; // (a fall's sheet)
            const double area = (b.position.x - a.position.x) * (c.position.z - a.position.z) - (c.position.x - a.position.x) * (b.position.z - a.position.z);
            GIANT_CHECK(area <= 1e-6); // (all wound one way: nothing folded over)
        }
        for (const render::WaterVertex& c : vs) {
            if (c.fall_time >= 0.0f || c.course_along < 0.0f) continue;
            // Its course is its own place (the river is straight along x), and it lies no lower than the river does
            // there: its bed is under it.
            GIANT_CHECK(std::fabs(static_cast<double>(c.course_along) - std::fmod(c.position.x, 512.0)) < 0.05 || c.position.x > 511.0);
            double own = -1e9;
            for (usize q = 0; q + 1 < r.path.size(); ++q) {
                const world::RiverPoint &p0 = r.path[q], &p1 = r.path[q + 1];
                if (c.position.x < p0.x - 1e-3 || c.position.x > p1.x + 1e-3) continue;
                const double f = std::clamp((c.position.x - p0.x) / std::max(p1.x - p0.x, 1e-9), 0.0, 1.0);
                const double at = p0.level + (static_cast<double>(p1.level) - p0.level) * f;
                own = own < -1e8 ? at : std::min(own, at);
            }
            GIANT_CHECK(c.position.y > own - 5e-3);
        }
        if (width > 14.0f) {
            // (How unevenly: the same row's bow against its mirror's across the river.)
            for (usize i = 0; i + 1 < vs.size(); ++i) {
                if (vs[i].fall_time >= 0.0f || vs[i + 1].position.y != vs[i].position.y) continue;
                const double off = vs[i + 1].position.x - vs[i].position.x;
                if (std::fabs(vs[i + 1].position.z - vs[i].position.z) < 0.1) continue;
                most = std::max(most, std::fabs(off));
                if (std::fabs(vs[i].position.z) < 4.0 && std::fabs(vs[i + 1].position.z) < 4.0) uneven = std::max(uneven, std::fabs(off));
            }
        }
    }
    GIANT_CHECK(most > 0.3 && uneven > 0.15);
    // A river of very many steps stays a small part of the scene's water, and still bows; one ending in a sea too.
    for (const bool to_sea : {false, true}) {
        world::Water r;
        r.name = "river";
        r.kind = world::WaterKind::river;
        r.flow = 2.0f;
        double x = 0.0, level = 700.0;
        for (int q = 0; q < 3900; ++q) {
            r.path.push_back({x, 0.0, 30.0f, static_cast<float>(level)});
            x += q % 2 == 1 ? 3.0 : 8.0;
            level -= q % 2 == 1 ? 0.3 : 0.0;
        }
        world::Water s;
        s.name = "sea";
        s.kind = world::WaterKind::sea;
        s.level = r.path.back().level;
        std::vector<world::Water> scene{r};
        if (to_sea) scene.push_back(s);
        WaterMeshes m;
        m.update(scene);
        GIANT_CHECK(m.indices().size() / 3 < render::k_max_water_triangles / 3);
        double bowed = 0.0;
        for (usize i = 0; i + 1 < m.vertices().size(); ++i) {
            const render::WaterVertex &a = m.vertices()[i], &b = m.vertices()[i + 1];
            if (a.position.y == b.position.y && a.position.x < 1000.0 && std::fabs(a.position.x - b.position.x) < 2.5) bowed = std::max(bowed, std::fabs(a.position.x - b.position.x));
        }
        GIANT_CHECK(bowed > 0.3);
    }
}

GIANT_TEST("water meshes: a river's plume stays inside the pool it runs into, never past its shore") {
    // A pool 20 m across at level 5 (x 55 to 75, z 12 to 28); a river 6 m wide along z = 20 ending
    // 5 m into it (x 0, 50, 60), flowing 2 m/s: its plume would reach 36 m out and fan to 15 m wide.
    world::Water pool;
    pool.name = "pool";
    pool.kind = world::WaterKind::lake;
    pool.level = 5.0f;
    pool.outline = {{55.0, 12.0}, {75.0, 12.0}, {75.0, 28.0}, {55.0, 28.0}};
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    r.flow = 2.0f;
    r.path = {{0.0, 20.0, 6.0f, 5.0f}, {50.0, 20.0, 6.0f, 5.0f}, {60.0, 20.0, 6.0f, 5.0f}};
    WaterMeshes m;
    m.update(std::vector<world::Water>{pool, r});
    // Every corner of the plume (past the mouth at x 50) inside the pool's shore.
    usize plume = 0;
    double furthest = 0.0;
    for (const render::WaterVertex& c : m.vertices()) {
        if (c.position.x <= 50.0 + 1e-6 || std::fabs(c.position.z - 20.0) > 20.0) continue;
        if (c.position.x > 55.0 + 1e-6 && std::fabs(c.position.y - 5.0) < 1e-6 && (c.flow_x != 0.0f || c.rapids != 0.0f)) {
            ++plume;
            GIANT_CHECK(c.position.x <= 75.0 + 1e-6 && c.position.z >= 12.0 - 1e-6 && c.position.z <= 28.0 + 1e-6);
        }
        if (std::fabs(c.position.z - 20.0) < 1e-6) furthest = std::max(furthest, static_cast<double>(c.position.x)); // (its middle)
    }
    GIANT_CHECK(plume > 0 && furthest > 74.0); // (out to its far shore)
    // Its current fades to nothing at that shore (not at a line), and nowhere is it narrower
    // than the river (no gap between the river's end and its plume).
    for (const render::WaterVertex& c : m.vertices()) {
        if (std::fabs(c.position.z - 20.0) < 1e-6 && std::fabs(c.position.x - furthest) < 1e-6) GIANT_CHECK(c.flow_x == 0.0f);
    }
    for (double x : {50.0, 60.0}) {
        double half = 0.0;
        for (const render::WaterVertex& c : m.vertices()) {
            if (std::fabs(c.position.x - x) < 1e-6 && std::fabs(c.position.z - 20.0) <= 8.0) half = std::max(half, std::fabs(c.position.z - 20.0));
        }
        GIANT_CHECK(half >= 3.0 - 1e-6);
    }
    // A sea just under the pool's level beside it: the plume still stays in the pool (the sea is
    // where a river's last end lies in it, not wherever it is near its level).
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.level = 4.9f;
    WaterMeshes s2;
    s2.update(std::vector<world::Water>{sea, pool, r});
    for (const render::WaterVertex& c : s2.vertices()) {
        if (c.position.x > 55.0 && std::fabs(c.position.z - 20.0) < 1e-6) GIANT_CHECK(c.position.x <= 75.0 + 1e-6);
    }
    // A pool elsewhere changed: the river is not cut again.
    world::Water other = pool;
    other.name = "other";
    for (world::WaterPoint& q : other.outline) q.x += 500.0;
    m.update(std::vector<world::Water>{pool, r, other});
    const usize cuts = m.rebuilds();
    other.level = 6.0f;
    m.update(std::vector<world::Water>{pool, r, other});
    GIANT_CHECK(m.rebuilds() == cuts);
    // The pool grown (to x 120): the plume is cut again, now running out to its reach (x 86: 36 m from its mouth).
    world::Water wide = pool;
    wide.outline[1].x = 120.0;
    wide.outline[2].x = 120.0;
    wide.outline[0].z = -40.0;
    wide.outline[1].z = -40.0;
    wide.outline[2].z = 80.0;
    wide.outline[3].z = 80.0;
    m.update(std::vector<world::Water>{wide, r});
    double reach = 0.0;
    for (const render::WaterVertex& c : m.vertices()) {
        if (std::fabs(c.position.z - 20.0) < 1e-6 && c.position.x > 50.0) reach = std::max(reach, static_cast<double>(c.position.x));
    }
    GIANT_CHECK(std::fabs(reach - 86.0) < 1e-6);
}

GIANT_TEST("water meshes: a cut leaves a rectangle out of lakes and rivers, the rest of their area kept") {
    WaterMeshes meshes;
    std::vector<world::Water> water{lake({{0, 0}, {40, 0}, {40, 40}, {0, 40}})};
    meshes.update(water);
    const auto drawn_area = [&] {
        double sum = 0.0;
        const auto v = meshes.vertices();
        const auto t = meshes.indices();
        for (usize i = 0; i + 2 < t.size(); i += 3) {
            const DVec3& a = v[t[i]].position;
            const DVec3& b = v[t[i + 1]].position;
            const DVec3& c = v[t[i + 2]].position;
            sum += std::fabs((b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x)) * 0.5;
        }
        return sum;
    };
    GIANT_CHECK(std::fabs(drawn_area() - 1600.0) < 1e-6);
    const u64 before = meshes.version();
    meshes.set_cut(WaterMeshes::Cut{10, 10, 20, 25}); // inside: 150 m^2 out
    GIANT_CHECK(meshes.version() != before);
    GIANT_CHECK(std::fabs(drawn_area() - 1450.0) < 1e-6);
    for (const render::WaterVertex& v : meshes.vertices()) {
        GIANT_CHECK(v.position.y == 2.0); // (at the lake's level, cut or not)
    }
    meshes.set_cut(WaterMeshes::Cut{30, -10, 60, 10}); // over its corner: 100 m^2 out
    GIANT_CHECK(std::fabs(drawn_area() - 1500.0) < 1e-6);
    meshes.set_cut(WaterMeshes::Cut{-5, -5, 45, 45}); // all of it
    GIANT_CHECK(meshes.indices().empty());
    const u64 cut = meshes.version();
    meshes.set_cut(WaterMeshes::Cut{-5, -5, 45, 45}); // the same: nothing made again
    GIANT_CHECK(meshes.version() == cut);
    meshes.set_cut(std::nullopt);
    GIANT_CHECK(std::fabs(drawn_area() - 1600.0) < 1e-6);
}

GIANT_TEST("water meshes: whitecaps are the sea's and rough lakes', no river's") {
    world::Water w;
    w.kind = world::WaterKind::river;
    w.waves = 4.0f;
    GIANT_CHECK(water_look(w).caps == 0.0f);
    w.kind = world::WaterKind::lake;
    GIANT_CHECK(water_look(w).caps == 1.0f);
    w.waves = 0.25f;
    GIANT_CHECK(water_look(w).caps == 0.0f);
    w.waves = 0.6f;
    GIANT_CHECK(water_look(w).caps > 0.2f && water_look(w).caps < 0.8f);
    w.kind = world::WaterKind::sea;
    w.waves = 0.1f;
    GIANT_CHECK(water_look(w).caps == 1.0f);
}
