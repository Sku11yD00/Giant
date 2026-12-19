// The scene's water as the renderer's triangles (water plan W2c): lakes cut
// by ear clipping, rivers as strips, the sea as rings round the camera;
// made again only when the water changes.
#include "../src/water_meshes.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>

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
    GIANT_CHECK(camera_water(open, {50.0, 2.5, 5.0}, 1.0f).on);
    GIANT_CHECK(!camera_water(open, {50.0, 3.5, 5.0}, 1.0f).on);
    GIANT_CHECK(!camera_water(std::vector<world::Water>{pond}, {50.0, 1.0, 5.0}).on);
    pond.visible = false;
    GIANT_CHECK(!camera_water(std::vector<world::Water>{pond}, {5.0, 1.0, 5.0}).on);
}

GIANT_TEST("water meshes: below a fall of many steps its plunge pool churns white for 1.5 times its drop") {
    // A recipe's fall: 12 m down in twelve 1 m steps (each 1 m along), then level for 100 m; 8 m wide.
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    r.path.push_back({0.0, 0.0, 8.0f, 30.0f});
    for (int k = 0; k <= 12; ++k) r.path.push_back({50.0 + k, 0.0, 8.0f, 30.0f - static_cast<float>(k)});
    r.path.push_back({63.0, 0.0, 8.0f, 18.0f}); // (the step just past the foot, as the recipe keeps)
    r.path.push_back({170.0, 0.0, 8.0f, 18.0f});
    WaterMeshes m;
    const std::vector<world::Water> water{r};
    m.update(water);
    const auto v = m.vertices();
    // White at the foot (62), fading to none 18 m on (80): about half way at 71, none past.
    float at_71 = -1.0f, past = 0.0f, foot = -1.0f;
    for (const render::WaterVertex& c : v) {
        if (std::fabs(c.position.x - 62.0) < 1e-3) foot = std::max(foot, c.rapids);
        if (c.position.x > 81.0) past = std::max(past, c.rapids);
    }
    // (The level stretch's corners: the white at 71 m lies between them, as drawn.)
    double below = 1e9, above = -1e9;
    float white_below = 0.0f, white_above = 0.0f;
    for (const render::WaterVertex& c : v) {
        const double x = c.position.x;
        if (x >= 63.0 - 1e-6 && x <= 71.0 && x > above) { above = x; white_above = c.rapids; }
        if (x >= 71.0 && x < below) { below = x; white_below = c.rapids; }
    }
    if (below > above + 1e-6) at_71 = white_above + (white_below - white_above) * static_cast<float>((71.0 - above) / (below - above));
    GIANT_CHECK(foot == 1.0f);
    GIANT_CHECK(at_71 > 0.4f && at_71 < 0.6f);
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
    // The level stretches cut where their white fades (a width, 8 m, from the chute), the chute whole:
    // 2 + 1 + 2 quads, their corners shared across each cut (3 + 2 + 3 cuts of two).
    GIANT_CHECK(v.size() == 16 && m.indices().size() == 30);
    if (v.size() != 16) return;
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
    // Calm far from the chute, all white on it, fading over 8 m either side, and no line where one
    // quad meets the next: corners at one place agree.
    GIANT_CHECK(rapids_at(0.0) == 0.0f && rapids_at(92.0) == 0.0f && least_at(92.0) == 0.0f);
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
    // A waterfall (two points at one place, 3 m apart in level): all white, its slope the most; the
    // level water either side white where it meets it, fading over 8 m.
    r.path = {{0.0, 0.0, 8.0f, 10.0f}, {100.0, 0.0, 8.0f, 10.0f}, {100.0, 0.0, 8.0f, 7.0f}, {200.0, 0.0, 8.0f, 7.0f}};
    const std::vector<world::Water> fall{r};
    m.update(fall);
    const auto f = m.vertices();
    usize sheer = 0;
    for (const render::WaterVertex& c : f) {
        if (c.slope_x == -10.0f) {
            ++sheer;
            GIANT_CHECK(c.rapids == 1.0f && std::fabs(c.position.x - 100.0) < 1e-6);
        }
        if (std::fabs(c.position.x) < 1e-6 || std::fabs(c.position.x - 200.0) < 1e-6 || std::fabs(c.position.x - 92.0) < 1e-6 ||
            std::fabs(c.position.x - 108.0) < 1e-6) {
            GIANT_CHECK(c.rapids == 0.0f && c.slope_x == 0.0f);
        }
    }
    GIANT_CHECK(sheer == 4);
    // A gentler fall (0.06 a metre): half.
    r.path = {{0.0, 0.0, 8.0f, 10.0f}, {100.0, 0.0, 8.0f, 10.0f}, {120.0, 0.0, 8.0f, 8.8f}, {220.0, 0.0, 8.0f, 8.8f}};
    const std::vector<world::Water> gentle{r};
    m.update(gentle);
    float most = 0.0f;
    for (const render::WaterVertex& c : m.vertices()) most = std::max(most, c.rapids);
    GIANT_CHECK(std::fabs(most - 0.5f) < 0.01f);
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
    // Out in the lake (reach: 6 widths, 36 m): the middle slows steadily, the sides sooner, the
    // white fades, and the plume widens.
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
